# The content registry: live items, spells and AAs

Status: **built** (phase two step 4, "Live content changes" in the plan; branch `phase2/step4-content-db`). Every
slice is built and merged: 1 (the library), 2 (world builds, everyone reads through the registry), 3a (the apply
split), 3b (validation, `#content check`), 3c (segments, swap and acks), 4 (items in play follow), 5 (AAs live), 5b
(the AA table reset: the server half here, the client half on hailstone-client branch `content-feed`, not merged), 6
(history, undo, rollback, selective apply), 7 (running buffs keep their spell data, the owner's option A) and 8
(`content:export/import`, auto-export). See each slice for what else landed and how it differs. The live tests each
slice lists were run by the integrator at its wave's merge (the "live test fix" commits); where a slice below still
says "written, not run yet", that was its state when it was built. **Not run yet:** `mold.sh` (wave 4's manual check
of R3c's `m_summon_held`: a retired blade through a transformation mold; the combine is by hand). **Left for
later:** running buffs keep their data across zones and seamless moves (step 5, owner's choice 19); real deletes wait
for the management purge tool (choice 14). Revised once after review; section 18 lists what the review found and what changed. Aligned with hailstone-native.md,
quest-data.md and management.md: the shared numbers and the merged landing order (slices `R1`...`R8` here) are in
[step4-plan.md](step4-plan.md).

An admin edits items, spells or AAs in the content database and runs `#content apply`. Within seconds every zone
plays by the new data, players holding a changed item see it change, and nobody zones, logs out or patches. If the
change is wrong, `#content undo` takes it back the same way.

This builds on the content feed ([content-feed.md](content-feed.md)). The feed already journals versions per row and
sends spells, strings, base data, skill caps and zone names to Hailstone clients. The registry adds the server side:
versioned, immutable copies of items, spells and AAs that zones switch to between ticks. One apply does both.

## 1. What is in step 4 and what is not

In step 4:

- the registry for **items, spells and AAs**: immutable versioned snapshots, base and delta segments in shared memory,
  new ids without placeholder rows;
- one apply for the feed and the registry, run off world's main thread, reading one consistent snapshot, validated
  before anything is written;
- the swap at a tick boundary in every zone, acknowledgements back to world, retries for zones that fall behind;
- live objects following the change: items in play, AA bonuses and the changed AA abilities, spells (new casts at
  once, running buffs keep their data: slice 7, the largest; see section 17 for the cheaper option);
- deletes of anything that was ever applied are **retirements** (section 6.5): the record stays, nothing new hands
  it out;
- history, undo and rollback, and the hook the management audit log will use;
- git export and import of the journaled content tables.

Later, with reasons:

| Item | When | Why not now |
|---|---|---|
| NPC types, loot, merchants, factions, tradeskills, tasks, other `#reload` types | after step 4, one type at a time (plan) | each needs its own "what follows the change" rules; items, spells and AAs prove the mechanism first |
| Purging retired ids (really removing an item or spell players may hold) | management system | it must check player, runtime and bot tables and in-memory objects in every zone; retirement is safe without it (section 6.5) |
| Item instances holding a reference instead of a copy (memory) | memory reduction work | instances already hold a private copy (below); switching saves memory but is not needed for safety |
| Per-developer id ranges, "test world first" | management system | they need accounts and roles; selective apply (section 4, owner's choice) and git export/import cover the gap |
| Segments on several machines | step 5 (several machines) | one machine today; segments are plain files a host can fetch by hash later |
| Refreshing open merchant, loot and trade-view windows | later | rare; they show the new data when reopened |
| Change detection by database triggers | only if apply time matters | the full hash scan is always right and needs no extra privileges (section 5) |

## 2. What exists today

Items and spells:

- `shared_memory` (a separate program, run before the servers start) builds two files, `items` and `spells`, in the
  shared memory folder (`shared_memory/items.cpp:26`, `shared_memory/main.cpp:171-227`). Items are a
  `EQ::FixedMemoryHashSet<EQ::ItemData>` image (`common/fixed_memory_hash_set.h:46`), about 193 MB; spells are a
  `u32` count and a dense `SPDat_Spell_Struct` array, about 46 MB.
- Every zone and world map them read-write and shared (`common/memory_mapped_file.cpp:92-102`: `O_RDWR`,
  `ftruncate`, `MAP_SHARED`). Zones map them at boot (`zone/main.cpp:360-367`), world maps items
  (`world/world_boot.cpp:349`).
- Lookups: `SharedDatabase::GetItem` (`common/shareddb.cpp:1278`), `IterateItems` (`:1295`), and the global
  `spells` pointer with `SPDAT_RECORDS` (`zone/main.cpp:88-89`, `common/spdat.h:1761-1762`), indexed as `spells[id]`
  in about 1,260 places. `IsValidSpell` checks `SPDAT_RECORDS` (`common/spdat.cpp:951`).
- No code does pointer arithmetic on `spells` (grep for `spells +`, `spells-`, `spells++`: no hits besides unrelated
  locals). There are two `const_cast`s: `zone/zone_content_feed.cpp:67` (the feed's reload, below) and
  `zone/lua_parser.cpp:824` (`const_cast<SPDat_Spell_Struct*>(&spells[spell_id])`, which still compiles over a
  `const&`). Everything else is `spells[id].field`, `&spells[id]` or a `const auto&` binding, which compile unchanged
  over an object returning `const SPDat_Spell_Struct&`.
- The item row to record conversion is inline in `SharedDatabase::LoadItems(void*, ...)` (`common/shareddb.cpp:944`).
  It transforms on purpose: bools from ints (`placeable != 0` and others), fields cleared by rules
  (`Items:DisableLore` zeroes `LoreGroup`, `Items:DisableNoDrop` and friends, read at `:950-983`), `EQ::Clamp` of
  resists, heroic stats and combat stats to `int8` (`:1036-1137`), `CombatEffects` parsed from a string (`:1124`),
  long strings cut by `strn0cpy`, `BagSlots` clamped. The spell conversion is `LoadSpellRow`
  (`common/shareddb.cpp:1671`), in an anonymous namespace.

The use-after-free the plan describes, and what step 1 did:

- `LoadItems(prefix)` and `LoadSpells(prefix, ...)` reset the old mapping before mapping the new file
  (`common/shareddb.cpp:924`, `:1824`).
- Step 1 commit `a5379971a` removed `#hotfix`, `#load_shared_memory` and `#apply_shared_memory`. Zone and world
  ignore `ServerOP_ChangeSharedMem` (`zone/worldserver.cpp:3480-3486`, `world/zoneserver.cpp:1491-1494`). So the
  bug cannot be triggered today. Item and spell changes need a restart, apart from the feed's spell path below.
- `ItemInstance::m_item` does **not** point into shared memory. Every constructor makes a private heap copy
  (`common/item_instance.cpp:63`, `:84`, `:112`) and the destructor frees it (`:170`). So instances never dangled;
  they just never follow a change. The pointers that do point into the mapping and can outlive a call are few:
  `Lua_Item` and `Lua_Spell` (`zone/lua_item.h:36-46`, `zone/lua_spell.h:34-44`, `zone/lua_spell.cpp:27-32`), which
  Lua code can keep in a table across ticks. `say_link.h:114` and `zone/npc.cpp:1698` hold them only within a call.

The content feed's spell path:

- On a new version a zone re-reads changed `spells_new` rows and `memcpy`s them over their records in the shared
  spell mapping (`SharedDatabase::ReloadSpells`, `common/shareddb.cpp:1884`, called from
  `zone/zone_content_feed.cpp:67`). Because the mapping is `MAP_SHARED`, every zone writes the same file, and a zone
  booted later maps the file the running zones already patched, so it sees the patched records. Two problems remain:
  - every zone process writes the shared bytes while other zone processes may be reading them mid-tick (torn reads);
  - each zone re-reads the database after world's apply, so an edit made in between reaches zones unapplied, and the
    last zone to write decides what all of them play.
  The registry replaces this path (slice 3c).
- The feed's spell payload is the whole `spells_new` row (`SpellsNewRepository::GetSpellFileLinesById`,
  `common/repositories/spells_new_repository.h:68`), so its hash covers every column the server reads. Only
  `damageshieldtypes` is extra.
- `Feed::Apply` (`common/content_feed.cpp:1062`) runs on world's main thread. It calls static helpers that touch no
  member (`EnsureTables :780`, `ReadJournal :810`, `WriteJournal :847`, `MarkResend :936`, `ReadSource :972`) and
  free functions (`Plan`, `Restore`, `common/content_feed.h:138`, `:145`), then mutates the singleton: `SetState`
  (`:583`), `m_loaded`, and the transfer cache via `GetTransfer` (`:631-672`), which `Answer` also uses
  (`world/world_content_feed.cpp:158`).
- `WriteJournal` opens its own transaction (`TransactionBeginStrict`, `common/content_feed.cpp:849`).

AAs:

- Each zone loads them into `Zone::aa_abilities` and `Zone::aa_ranks` (`zone/zone.h:266-267`) with
  `ZoneDatabase::LoadAlternateAdvancementAbilities` (`zone/aa.cpp:1772`) and links ranks in
  `Zone::LoadAlternateAdvancement` (`zone/aa.cpp:1713`). Mobs keep owned ranks by id (`zone/mob.h:1925`).
- `#reload aa` reloads in place and sends only the AA exp bar (`zone/worldserver.cpp:4655-4657`). Bonuses are not
  recalculated and the table is not resent, so players see nothing until they zone.
- `Client::SendAlternateAdvancementTable` (`zone/aa.cpp:897-911`) sends one or two `OP_SendAATable` packets per
  ability in the zone: hundreds per client.

The Hailstone client already takes the item and AA updates the registry sends:

- An item packet of type `0x67` (`ItemPacketTrade`) replaces the item in its slot and refreshes every display showing
  that serial (`src/net/game_connection_items.cpp:270-292`). For the cursor slot it replaces whatever the client's
  cursor holds (`:287-291`, `CursorOrigin::Unknown`); the client knows only the front of the server's cursor queue.
- `OP_SendAATable` replaces a known rank id (`src/game/alt_adv.h:143-144`,
  `src/net/game_connection_progress.cpp:76-77`). Nothing removes a rank from the table; `OP_ClearAA` clears only the
  owned list (`src/game/alt_adv.h:180`).

## 3. Overview

```
admin edits content tables  ->  #content apply (GM, console, later the management API)
          |
world, apply worker thread (RunApply: touches no Feed member):
  one consistent read-only snapshot: journal, feed payloads, SQL hashes, changed rows, reference id sets
  Plan, build records, validate everything                       -- refuse: nothing written, reason to the GM
  write segment files for version N (temp names, then renamed)
  one content-DB transaction: journal rows, version, history
  publish: rename "current" to name version N; build the feed's full transfer from the next state
          |
world main thread (Feed::Adopt): take the feed state and transfer, swap world's own registry version,
  ServerOP_HailstoneContentVersion to zones
          |
each zone: map version N's segments (between ticks), swap at the next tick boundary,
           run the follow-ups (items in play, AAs, buffs), send feed notices, ack world
          |
world tells the GM: "version N applied, 12 of 12 zones took it"; zones that did not are retried
          |
worker, afterwards: git export and commit of the changed keys (if on)
```

## 4. Change sets

Decision: a change set is "what the content tables hold now, compared with the journal", exactly as the feed works.
Admins and tools edit the content database directly and apply. Reason: the feed already works this way, Spire-style
tools and SQL keep working, and there is one source of truth. A staging table would duplicate every content table.

hs-control's drafts (management.md, "Change sets": `hs_change_sets`, `hs_change_set_rows`) are a layer **above**
this, not a second definition. A draft is not content: it reaches the content tables only when hs-control
publishes it, and the publish writes the draft's rows and then runs this design's apply pipeline (`RunApply`, kind
`publish`, section 8.1) in the same transaction. So what this section calls a change set is what that publish's plan
finds: the draft's rows plus any direct edits made since the last apply. The journal and history stay the record of
what went live; the drafts are hs-control's work in progress.

The cost: an apply publishes every dirty row, including another developer's half-finished edit, and nothing in step
4 stops that. Proposed, for the owner (section 17): **selective apply**,
`#content apply only <domain>:<key>[,<key>...] [note]` (and `<domain>:*`). `Plan` takes only the selected keys from
the source and keeps the journal's entry for every other key, so other dirty rows stay dirty and `#content check`
keeps reporting them. Validation runs on the selected rows against the next state, which is the journal's version
for everything not selected (built records come from the current segments, not the tables). Small: a filter in
`Plan` and a parser. If approved it goes in slice 6 beside history; otherwise it is not built. If approved,
hs-control's publish uses it too (`ApplyInput.only` = the change set's keys), so a publish no longer carries other
people's direct edits; they stay dirty for `#content apply` (management.md, "Direct edits outside change sets").

Commands (all status 255, in `zone/gm_commands/content.cpp`, carried to world in `ServerOP_HailstoneContentApply`):

| Command | Does |
|---|---|
| `#content apply [note]` | validates and applies; the note goes into history |
| `#content check` | validates and reports what an apply would change, with warnings; writes nothing |
| `#content check all` | also lists every unchanged row that breaks a strict rule (legacy rows, section 6.1) |
| `#content status` | today's output, plus the registry: base and delta versions, build hash, record counts, segment sizes, each zone's version, zones behind |
| `#content undo` | rolls back the last version (section 11) |
| `#content rollback <version>` | puts the content back as it was at that version, as a new version |
| `#content history <domain> <key>` | lists the versions at which that row changed, who applied them, and the notes |

World console gets the same verbs (`content apply` and so on), for hs-control and scripts. Only one apply, check or
rollback runs at a time; a second one is answered "an apply is running". Across processes the Applier takes the
publish lock that hs-control, `quest-data:put`, `policy:import` and `content:import` also take
(`GET_LOCK('hs_content_publish', ...)` on its own connection, management.md "Publishing"): timeout 0 for a GM or
console request ("content is being published, try again in a few seconds"), up to 60 s for the boot apply. The lock
is built in slice 3a, so world's main thread never waits on it.

Decision: the apply runs on a world worker thread with its own `Database` connection to the content DB only, and its
result comes back to the main thread as a message. Reason: hashing the items table takes seconds, and world's main
loop must keep answering logins (plan, "Threading model"). Nothing in the apply reads player or runtime tables
(section 6.5), so the worker survives the content DB moving to its own server. The apply at boot calls the same
function inline.

## 5. Journal and domains

The registry uses the feed's journal (`hs_content_feed`, `hs_content_meta`; `common/content_feed.cpp:780`) and
version counter. New domains are **server-only**: they are journaled and versioned like the others but never put in a
transfer body.

The domain numbers are one table in `common/content_feed.h` (quest-data.md section 5.1, built by hailstone-native.md
slice N1; the full list is in step4-plan.md). This design's rows of it:

| Domain | Number | Source | Key | Fed to clients |
|---|---|---|---|---|
| Strings, spells, base data, skill caps, zones | 1-5 | as today | as today | yes |
| (policy, kit categories: hailstone-native.md) | 6, 7 | | | yes |
| Items | 16 | `items` | `<id>` | no (items go by item packets) |
| Spell server data | 17 | `damageshieldtypes` | `<spellid>` | no |
| AA abilities | 18 | `aa_ability` | `<id>` | no (AAs go by `OP_SendAATable`) |
| AA ranks | 19 | `aa_ranks` | `<id>` | no |
| AA rank effects | 20 | `aa_rank_effects` | `<rank_id>` (all its rows) | no |
| AA rank prerequisites | 21 | `aa_rank_prereqs` | `<rank_id>` (all its rows) | no |
| (quests: quest-data.md; kits, server policy: hailstone-native.md) | 22, 23, 24 | | | no |

Decision: server-only domains are numbered from 16 (`hs::content::kFirstServerDomain`, with
`hs::content::ServerOnly()`). Reason: the changed domain mask is a `u32` (`DomainBit(d) = 1u << d`,
`common/content_feed.h:73`, `common/servertalk.h:824`), so domains go up to 31, and a gap leaves room for more fed
domains (8-15).

Hashes for this design's server-only domains (16-21) are computed by MariaDB, not from payloads in world's memory.
Other server-only domains choose through their `DomainHandler` (hailstone-native.md "Numbers shared"): quests (22)
are hashed rows with an FNV-1a hash of their canonical JSON; kits and server policy (23, 24) are small payload rows.

```sql
SELECT id, CONV(LEFT(MD5(CONCAT_WS(0x1f, IFNULL(CAST(`c1` AS CHAR), 0x00), ...)), 16), 16, 10) FROM items
```

The column list is `kItemBuiltColumns` in `common/content_build.cpp`, kept beside `BuildItem`: exactly the columns
`BuildItem` reads. Bookkeeping columns it ignores (`updated`, `created`, `serialized`, `verified`, `source`; see
`common/repositories/base/base_items_repository.h:468-577`) are left out, so touching them makes no version and no
refresh. A unit test (`ItemColumnsTest`) changes each listed column and checks the built bytes or a validation result
move, and changes each unlisted column and checks the built bytes do not. Multi-row keys (effects, prerequisites)
hash with `GROUP_CONCAT` ordered by slot or `aa_id`; the AA, `damageshieldtypes` lists come from their repositories'
`Columns()` (all are built).

Decision: hash in SQL and keep no payload for server-only rows. Reason: the feed keeps every payload in memory
(`Stored::payload`, `common/content_feed.h:104-111`); for items that would be about 200 MB in world. With SQL hashes
world holds about 120,000 × (key + 8 bytes).

### 5.1 One snapshot for the whole read

The read phase runs on the worker's connection inside
`START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY` (InnoDB, `REPEATABLE READ`): the journal, the feed payloads,
the SQL hashes, the full rows of changed keys (`WHERE id IN (...)`, batches of 1,000), `damageshieldtypes`, the AA
tables, and the reference id sets for validation (section 6.4). Then `COMMIT`. Every read sees one moment, so the
journal hash, the built record, the history `row_data` and the reference checks agree. History is written from the
same rows the records were built from, not read again. An edit committed during the apply is not seen; its row
stays dirty for the next apply.

Decision: snapshot, not hashing in C++. Reason: hashing in C++ would need every item row in world's memory each
apply; the snapshot costs nothing extra.

### 5.2 Code changes in `common/content_feed.{h,cpp}`

- `Row` gains `bool hashed` and `uint64 hash`: a row whose hash is given has no payload. `Plan`
  (`common/content_feed.cpp:370`) uses `row.hashed ? row.hash : Hash(row.payload)`.
- `Restore` (`:145` in the header) keeps a hashed journal row as served when the source hash matches and withholds it
  otherwise, the same as a payload row; it never needs the payload, because server-only rows are served from
  segments. `MarkResend` never marks a server-only row (the agreed rule, built in N1). `Validate` skips the payload
  checks for hashed rows. Both covered in `HashedRowTest`.
- `BuildBody` (`:520`) and `BodySize` skip domains at or above 16 (built in hailstone-native.md slice N1, before this
  design's slices that need it). A version that changed only server-only domains gives clients an empty delta; that
  costs one small transfer and keeps a single version number.
- `ReadSource` (`:972`) reads the new domains, inside the caller's snapshot. Domains with a registered
  `DomainHandler` (N1) are read through it; 16-21 may use it or direct code.
- `Plan` gains `bool force_bump = false` (slice 3a): when true and nothing differs, `next` is the journal at
  `version + 1` with no changed rows. hs-control's publish uses it (every publish is one version, management.md) and
  so does quest-data.md's reconcile (its 5.3).
- `Changes` gains `std::vector<uint32> Ids(uint8 domain) const` (the feed has `SpellIds()`) and, per key, whether it
  is added, changed, deleted or baseline (section 6.1).
- `WriteJournal` (`:847`) is split: `WriteJournalBody(Database&, const State&, const Changes&, std::string&)` runs
  inside a transaction the caller owns, and `WriteJournal` keeps its signature as begin, body, commit. Reason: a
  nested `START TRANSACTION` in MariaDB commits the open one; the registry and rollback need the journal, versions
  and history (and for rollback the content rows) in one transaction. This replaces management.md's earlier
  `WriteJournal(..., own_transaction)`: hs-control calls `WriteJournalBody` through `RunApply` (kind `publish`).
- `Feed::Apply` is split (section 8.1): a free `RunApply` for the worker and a member `Feed::Adopt` for the main
  thread. There is one `Feed::Adopt`, taking an `ApplyOutput`. Adopting a journal that another process wrote
  (hs-control's publish) is `RunApply` kind `adopt` (8.1), not a second `Adopt` signature.
- All of these changes to `common/content_feed.*` and the new `common/content_apply.*` are owned by this design's
  slice 3a; management.md and quest-data.md use them and do not edit those functions.
- A free `BuildTransfer(const State&, uint32 from)` holds the body of `GetTransfer` from `BuildBody` to compression
  (`:631-656`). `GetTransfer` calls it and keeps the cache as today.

### 5.3 Tables (content DB)

`hs_content_meta` grows:

| Column | Type | |
|---|---|---|
| `applied_by` | `VARCHAR(64) NOT NULL DEFAULT ''` | the GM name, `console`, `boot`, or a tool's name |
| `registry_version` | `INT UNSIGNED NOT NULL DEFAULT 0` | the version whose segments were published |
| `build_hash` | `BIGINT UNSIGNED NOT NULL DEFAULT 0` | the build the published segments were made with (section 7.4) |

New `hs_content_versions`, one row per version:

| Column | Type | |
|---|---|---|
| `version` | `INT UNSIGNED NOT NULL` PK | |
| `set_id` | `BIGINT UNSIGNED NOT NULL` | |
| `applied_at` | `TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP` | |
| `applied_by` | `VARCHAR(64) NOT NULL` | |
| `kind` | `TINYINT UNSIGNED NOT NULL` | 1 apply, 2 boot apply, 3 undo, 4 rollback, 5 import, 6 hs-control publish (`applied_by` `hs-control:<admin>`; management.md links `hs_change_sets.content_version` to it) |
| `rollback_to` | `INT UNSIGNED NULL` | for kinds 3 and 4 |
| `note` | `VARCHAR(255) NOT NULL DEFAULT ''` | |
| `added`, `changed`, `removed` | `INT UNSIGNED NOT NULL` | `removed` counts retirements |
| `domains` | `INT UNSIGNED NOT NULL` | the changed-domain mask |
| `warnings` | `INT UNSIGNED NOT NULL DEFAULT 0` | legacy-rule warnings at this version |

New `hs_content_history`, one row per changed key per version:

| Column | Type | |
|---|---|---|
| `domain` | `TINYINT UNSIGNED NOT NULL` | |
| `row_key` | `VARCHAR(64) NOT NULL` | |
| `version` | `INT UNSIGNED NOT NULL` | |
| `op` | `TINYINT UNSIGNED NOT NULL` | 1 upsert, 2 delete (retire) |
| `row_data` | `MEDIUMBLOB NULL` | zlib of a JSON object of the source row's columns (a JSON array for multi-row keys); NULL for a delete |
| | PK `(domain, row_key, version)`, KEY `(version)` | |

All three are written in one transaction with the journal (`WriteJournalBody`), so a version, its journal rows and
its history appear together or not at all. `EnsureTables` (DDL, which commits implicitly) runs before any
transaction. These are engine tables, so they are made by `EnsureTables` when missing, not by custom migrations
(the step 4 rule, step4-plan.md).

## 6. Validation

Everything is checked before anything is written. The first failures (up to 20) go back to the GM with domain, key,
column and reason; warnings are counted and the first 20 listed.

### 6.1 Which rules apply to which rows

Each key in the next state is one of:

| Class | Meaning | Rules |
|---|---|---|
| added | no journal entry before, and its domain was already journaled | strict: a failure refuses the apply |
| changed | an earlier journal entry whose hash differs | strict |
| baseline | its domain has no journal rows yet (first apply that journals it, or a new set) | legacy: failures are warnings |
| unchanged | journal hash equals source hash | legacy, and only checked by `#content check all` and by reference checks of deletes |

Decision: legacy rows never block. Reason: stock PEQ data has items whose effects name missing spells and values
outside the clamp ranges; the first apply that journals domains 16-21 sees every row as new, and refusing it would
make the registry impossible to switch on. `#content check all` lists them so admins can clean up. A baseline or
unchanged row is still built exactly as `LoadItems` builds it today (clamps and cuts included), so behaviour does not
change. Unit test `BaselineWarnTest`: the first apply over a table holding broken rows succeeds and reports the
warnings; a later change to one of them is refused.

### 6.2 Items (domain 16)

- id from 1 to 1,048,575. Decision: RoF2 item links carry the id as five hex digits (`common/say_link.cpp:61`).
- Conversion check, against `kItemColumnKinds` beside `BuildItem` in `common/content_build.cpp`, one entry per
  built column:

  | Kind | Columns (examples) | Check |
  |---|---|---|
  | exact | `hp`, `mana`, `ac`, `price`, `delay`, `damage`, most numbers | the value fits the field's type unchanged |
  | bool | `placeable`, `nopet`, `notransfer`, `attuneable`, `potionbelt`, `artifactflag`, `questitemflag`, ... | any value; built as `!= 0` |
  | rule | `loregroup` (DisableLore), `nodrop`, `norent`, `notransfer`, `nopet`, `attuneable`, `potionbelt`, the focus effects | the column is checked as its own kind; the rule's override is not compared |
  | clamped | resists, heroic stats, `accuracy`, `avoidance`, `shielding`, `spellshield`, `strikethrough`, `stunresist`, `light` | strict rows: inside the clamp range (`-128`..`127`), else refused; legacy rows: warning, then clamped as today |
  | parsed | `combateffects` | empty or a number in `-128`..`127` |
  | string | `Name` (64), `Lore` (80), `IDFile` (30), `ClickName` and the other effect names (65), `CharmFile` (32), `Filename` (33), `Comment` (255) (`common/item_data.h:361-541`) | fits with the terminator; `Name` not empty; strict rows refused, legacy rows cut as today |

  `ItemColumnKindsTest` runs a fixture of stock PEQ rows (`tests/fixtures/items_peq_sample.sql`, about 200 rows
  chosen to cover every kind, including known odd ones) through it: no strict failure on rows whose only oddities
  are the documented transforms. The live test of slice 3b runs `#content check all` on the full stock table and
  records the warning count.
- Client limits: `RoF2::ItemWireLimits()` in `common/patches/rof2.cpp`, beside `SerializeItem` (`:7712`), lists each
  `EQ::ItemData` field the encoder writes with the range of the RoF2 struct member it goes into
  (`common/patches/rof2_structs.h:4791` onward). A built record whose field does not survive that width is refused
  (strict) or warned (legacy). The ranges are cross-checked by hand against the value-limits register
  (`docs/audit/value-limits-register.md`, plan "Value limits audit") when the table is written. `ItemWireTest`: a
  value one past each range is refused; a lint test reads `SerializeItem` for `item->Field` uses and fails when a
  field has no entry.
- `bagslots` from 0 to `EQ::invbag::SLOT_COUNT` (strict rows refused, no longer clamped).
- `clickeffect`, `proceffect`, `worneffect`, `focuseffect`, `scrolleffect`, `bardeffect`: 0, -1, or a spell in the
  next state that is not retired.
- A container that was ever journaled does not lose slots or stop being a container (`bagslots` lower, or
  `itemclass` changed). Decision: refuse for every journaled container instead of querying who holds one. Reason:
  the query needs the player DB from the worker, and moving items out of vanishing slots is not worth building; an
  admin who needs a smaller bag makes a new item.

### 6.3 Spells (domains 2 and 17)

On top of the feed's checks (id 1 to 45,000, 237 fields, no `^`):

- `effectid1`-`effectid12`: 254 (blank) or an effect the server knows (`SE_*` up to the highest in `spdat.h`).
- `components1`-`4`, `NoexpendReagent1`-`4`: 0, -1, or an item in the next state that is not retired.
- `RecourseLink`: 0 or a live spell in the next state.
- Spell ids inside effect values: `kSpellIdEffects` in `common/content_build.cpp` lists each SPA whose base, limit
  or max holds a spell id, taken from the `spdat.h` comments: `WeaponProc` 85, `LimitSpell` 139 (absolute value),
  `RangedProc` 201, `SkillAttackProc` 288 (max), `CastOnFadeEffect` 289, `DefensiveProc` 323, `CastOnRuneFadeEffect`
  333, `TriggerOnCast` 339 (limit), `SpellTrigger` 340, `ProcOnKillShot` 360, `ProcOnSpellKillShot` 365,
  `CastOnFadeEffectAlways` 373, `ApplyEffect` 374, `SympatheticProc` 383 (limit), `CastOnCurer` 386, `CastOnCure`
  387, `CastonNumHitFade` 406, `CastonFocusEffect` 407, `AddMeleeProc` 419, `TriggerOnReqTarget` 442,
  `TriggerOnReqCaster` 443, `Weapon_Stance` 476, `Fc_Cast_Spell_On_Land` 481. The named slot must be 0 or a live
  spell. The same table checks AA rank effects (domain 20).
- A `damageshieldtypes` row names a spell in the next state.

### 6.4 AAs (domains 18-21)

- Rank id from 1 to 49,998 (the client's AA window walks 0 to 49,998, `src/game/alt_adv.h:176`).
- An enabled ability's `first_rank_id` exists; following `next_id` from it reaches -1 without a cycle and without
  passing a rank that belongs to another ability; each rank's `prev_id` agrees with the chain.
- `spell_type` (the recast timer) from 0 to 99 (the client keeps 100 timers, `src/game/alt_adv.h:75`).
- A rank's `spell` is 0, -1 or a live spell in the next state; each prerequisite's `aa_id` is an ability in the next
  state; effect values that hold spell ids per `kSpellIdEffects`.
- `title_sid`, `desc_sid`, `upper_hotkey_sid`, `lower_hotkey_sid`: -1 or a `db_str` row in the next state (warning
  only: a missing string shows blank, nothing breaks).
- `classes` uses only bits for classes 1-16.
- An ability or rank that was ever journaled is not deleted: the apply is refused with "disable it (enabled = 0)".
  Owners keep it in the database, it gives no bonus, and it comes back if enabled again. Decision: AAs have an
  enabled flag, so retirement (below) is not needed for them.

### 6.5 Deletes are retirements

Decision: deleting an item or spell row whose id has a journal entry **retires** it instead of removing it. Reason:
copies of an item live in many player and runtime tables (`inventory` with `augslot1`-`6`, `sharedbank`,
`guild_bank`, `bot_inventories`, `character_pet_inventory`, `character_corpse_items`, `keyring`, `trader`, `buyer`,
`buyer_trade_items`, `character_parcels`, `object_contents`, `merchantlist_temp`, `character_evolving_items`) and in
memory (loot an NPC already rolled, unsaved ground objects, a merchant's temporary stock), and spells in
`character_spells`, `character_memmed_spells`, `character_buffs`, `character_pet_buffs`, bot and merc buffs and
running buffs. A check over all of them is racy (anything can hand the id out between the check and the swap) and
needs the player and runtime DBs. A retired record cannot be lost.

- The record of a retired id stays in the segments, flagged (section 7.2). `GetItem` and `spells[id]` still return
  it, so everything already held loads, works and saves as before.
- Nothing new hands it out: `Client::SummonItem` (`zone/client.h:1358`; GM commands and quest summons go through it)
  refuses a retired id with "item N is retired"; `Mob::CastSpell` refuses a new cast of a retired spell by a client
  ("that spell no longer exists"); `#find` marks it `(retired)`.
- Content that would hand it out must stop first: a delete is refused while an unchanged content row still names the
  id, with the table named. Item references: `lootdrop_entries.item_id`, `merchantlist.item`,
  `tradeskill_recipe_entries.item_id`, `starting_items.item_id`, `ground_spawns.item`, `forage.Itemid`,
  `fishing.Itemid`, `task_activities.item_id_list`, `tasks.reward_id_list`, `alternate_currency.item_id`,
  `doors.keyitem`, spell components, `hs_fellowship_kits.material_item_id` (hailstone-native.md), and quest data
  (`hs_quest_handin.item_id` and the `item`/`items` arguments of `hs_quest_action`, quest-data.md). Spell
  references: item effects, AA rank `spell` and effects, `npc_spells_entries.spellid`,
  `bot_spells_entries.spell_id`, `merc_spell_list_entries.spell_id`, `task_activities.spell_list`, other spells'
  `RecourseLink` and `kSpellIdEffects` slots, `hs_fellowship_kits.spell_id`, and the `spell` arguments of
  `hs_quest_cond`/`hs_quest_action`. All are content tables (`common/database_schema.h:201-290`, plus the step 4
  tables), read as id sets inside the snapshot (5.1). The list-valued columns (`item_id_list`, `reward_id_list`,
  `spell_list`) are split on `|` in C++; the JSON arguments with `JSON_VALUE`. A domain's own validation (quest data,
  kits) treats a retired id as missing for anything it would hand out new.
- A retired id can be brought back by inserting the row again (an ordinary change).
- An id that was added and deleted before any apply never reaches the journal and needs nothing.
- Really removing retired ids is the purge tool in the management system (section 1).

The fed spell domain still sends the delete to clients, so a Hailstone client shows a retired spell's id as unknown.
A held buff of a retired spell keeps running on the server.

## 7. The registry

### 7.1 Files

World writes every segment; zones only map them. Decision: one builder. Reason: every zone sees the same bytes for a
version, nobody reads tables that may hold unapplied edits, and the database is read once per apply, not once per
zone (the two feed problems in section 2).

Folder: `<SharedMemoryPath>/content/<set id, 16 hex digits>/`. Files are written under a `.tmp` name, synced and
renamed. After the rename a file is never written again. `<b>` below is the build hash in 16 hex digits.

| File | What |
|---|---|
| `items.base.<v>.<b>` | every item record at version v |
| `spells.base.<v>.<b>` | every spell record at version v |
| `items.delta.<v>.<b>` | every item changed or retired since the base this version lies over |
| `spells.delta.<v>.<b>` | the same for spells |
| `aa.<v>.<b>` | all AA rows at version v |
| `v<v>.<b>.manifest` | which files make version v for build b |
| `current` | the version zones load at boot: one line, `<set id> <version> <build hash>`; replaced by rename |
| `current.<b>` | since step 5 (slice D5-2b, hot-patch-ops.md 4.5.1): the same line for build b alone. Each build's processes read their own; `current` stays a copy of world's for one release |

Decision: the build hash is in every name. Reason: in step 5 two builds with different `ItemData` layouts can run
side by side during a hot patch and must not write the same file.

Decision: deltas are cumulative (everything since the base), not a chain. Reason: a lookup checks one delta and then
the base; a zone that skipped versions maps one file. When a delta passes `Content:RegistryCompactPercent` of its
base (default 25), world writes a new base instead, and the next delta starts empty.

Decision: AAs are one small file per version, rebuilt whole. Reason: a few thousand abilities and some tens of
thousands of ranks; a delta format would cost more than it saves.

Linux keeps a mapping valid after its file is deleted, so world deletes segment files of versions that are not
current and older than `Content:SegmentKeepMinutes` (default 10). A zone that finds a file gone reads `current` again.
Since D5-2b "not current" means named by no `current.<b>` of any build, so another release's version is never pruned
until its layout is retired (`world content:retire-layout`, which D5-6 runs at commit and rollback; hot-patch-ops.md
4.5.1).

### 7.2 Byte layouts

All little-endian. Every segment starts with this 64-byte header:

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x47525348` (`HSRG`) |
| 4 | `u16 format` | 1 |
| 6 | `u16 kind` | 1 items base, 2 items delta, 3 spells base, 4 spells delta, 5 AA |
| 8 | `u64 set_id` | |
| 16 | `u32 version` | the content version it was built for |
| 20 | `u32 base_version` | a delta: the base it lies over; otherwise equal to `version` |
| 24 | `u32 record_size` | `sizeof(EQ::ItemData)` or `sizeof(SPDat_Spell_Struct)`; 0 for AA |
| 28 | `u32 record_count` | |
| 32 | `u32 retired_count` | |
| 36 | `u32 max_id` | |
| 40 | `u64 build_hash` | section 7.4 |
| 48 | `u64 body_hash` | 64-bit FNV-1a of the bytes after the header (`hs::content::Hash`) |
| 56 | `u64 body_size` | |

A reader refuses a file whose magic, format, kind, set, `record_size` or `build_hash` differs from what it expects,
or whose size is not `64 + body_size`. Decision: world checks `body_hash` after writing and before the rename; zones
do not hash bodies. Reason: a renamed file is never written again, and hashing 48 MB to 193 MB on a zone thread
would stall every zone for hundreds of milliseconds. `#content verify` hashes every mapped file on a helper thread in
each zone and reports, for when corruption is suspected. In step 5, a host that fetches files from another machine
checks the hash on its fetch thread.

Items base body: the `FixedMemoryHashSet<EQ::ItemData>` image exactly as `SharedDatabase::LoadItems(void*, ...)`
writes it today, padded to 64, then `retired_count` × `u32 id` sorted. Spells base body: `u32 count`, then `count` ×
`SPDat_Spell_Struct`, indexed by id, as today, padded, then the retired ids.

Delta body:

```
record_count    x { u32 id, u32 version, u32 flags, u32 reserved }   sorted by id; version = the content version the
                                                                      record last changed at; flags bit 0 = retired
zero padding to a multiple of 64
record_count    x record (record_size bytes), in index order
```

The header's `retired_count` counts index entries with bit 0. In step 4 nothing is ever removed outright, so there
are no tombstones; the purge tool will add a flag bit for them.

AA body, four sections in this order, each `u32 count` then `count` records:

```
ability:  u32 id, i32 category, i32 classes, i32 races, i32 drakkin_heritage, i32 deities, i32 status, i32 type,
          i32 charges, i32 first_rank_id, u8 grant_only, u8 enabled, u8 reset_on_death, u8 auto_grant_enabled,
          u16 name_len, name bytes
rank:     u32 id, i32 upper_hotkey_sid, i32 lower_hotkey_sid, i32 title_sid, i32 desc_sid, i32 cost, i32 level_req,
          i32 spell, i32 spell_type, i32 recast_time, i32 expansion, i32 prev_id, i32 next_id        (52 bytes)
effect:   u32 rank_id, u32 slot, i32 effect_id, i32 base1, i32 base2                                (20 bytes)
prereq:   u32 rank_id, i32 aa_id, i32 points                                                       (12 bytes)
```

These are the columns of the four repositories (`common/repositories/base/base_aa_*_repository.h`). Disabled
abilities are written too; the zone's builder skips them, as the `enabled = 1` query does today.

Manifest (`v<v>.<b>.manifest`), text, one `key=value` per line, so an admin can read it:

```
set=0123456789abcdef
version=42
build_hash=...
items_base=items.base.40.<b> <body_hash hex>
items_delta=items.delta.42.<b> <body_hash hex>
spells_base=spells.base.40.<b> <body_hash hex>
spells_delta=spells.delta.42.<b> <body_hash hex>
aa=aa.42.<b> <body_hash hex>
```

A delta line may be absent (no changes since the base). A zone checks that each header's `body_hash` equals the
manifest's.

### 7.3 Code

New `common/content_registry.{h,cpp}`, namespace `hs::content`:

```cpp
class Mapping;                          // one mapped segment file, read-only (PROT_READ, MAP_SHARED); unmaps on destruction
struct SpellSlot { const SPDat_Spell_Struct* rec; uint32 since; bool retired; };

class Version {                         // immutable once built
public:
    uint64 SetId() const; uint32 Number() const; uint32 BaseNumber() const; uint64 BuildHash() const;
    const EQ::ItemData* Item(uint32 id) const;          // delta first, then the base; retired items are returned
    bool ItemRetired(uint32 id) const;
    const EQ::ItemData* NextItem(uint32* id) const;     // IterateItems order: ascending id over base and delta
    const SPDat_Spell_Struct& Spell(int32 id) const;    // a zeroed record for an id it lacks
    bool SpellRetired(int32 id) const;
    uint32 SpellSince(int32 id) const;
    int32 SpellCount() const;                           // max spell id + 1
    const AaData& Aa() const;                           // the parsed AA rows
    std::vector<uint32> ItemsChangedSince(uint32 v, bool* all) const;  // *all = true across a new base
    std::vector<uint32> SpellsChangedSince(uint32 v, bool* all) const;
private:
    std::shared_ptr<Mapping> items_base_, items_delta_, spells_base_, spells_delta_, aa_;
    std::unordered_map<uint32, const EQ::ItemData*> item_overlay_;  // from the delta index
    std::vector<SpellSlot> spell_index_;                             // dense, SpellCount() entries
};
using Pin = std::shared_ptr<const Version>;

class Registry {                        // one per process
public:
    static Registry& Instance();
    bool OpenCurrent(std::chrono::seconds wait, std::string& error);   // boot: read "current", map, check headers
    bool Prepare(uint64 set, uint32 version, uint64 build, std::string& error);  // map a new version beside the current one
    bool SwapPrepared();                                               // the tick boundary
    Pin  Current() const;
};

// The version game code reads. Set by the owning loop at the tick boundary; a thread_local in step 5.
const Version& Now();
```

Existing call sites stay as they are:

- `SharedDatabase::GetItem` and `IterateItems` become one-line wrappers over `Now().Item()` and `Now().NextItem()`.
  `items_mmf`, `items_hash`, `spells_mmf` and the prefix `LoadItems`/`LoadSpells` are deleted
  (`common/shareddb.h:157-198`).
- `spells` becomes an object, `extern const hs::content::SpellTable spells;`, whose `operator[](int32)` returns
  `const SPDat_Spell_Struct&` from `Now()`. `spells[id].field`, `&spells[id]` and `const auto&` bindings compile
  unchanged (section 2: no pointer arithmetic exists). The cast at `zone/lua_parser.cpp:824` stays or `questspell`
  becomes `const`; the one at `zone/zone_content_feed.cpp:67` goes (slice 2, below).
- `SPDAT_RECORDS` stops being a variable (`zone/main.cpp:89`, `common/spdat.h:1762`): `common/spdat.h` defines it as
  `(hs::content::Now().SpellCount())`. Decision: derive it from `Now()`, not set it at the swap. Reason: in step 5
  zone threads swap independently, and a process global would be wrong for all but one.
- `Lua_Item` and `Lua_Spell` keep a `Pin` beside their pointer, so a Lua table that keeps one across ticks keeps that
  version's segments mapped. A `Lua_Item` made from an `ItemInstance`'s own copy has no pin (unchanged).

Slice 2 only: `SpellTable` also holds a zone-private overlay, `std::unordered_map<int32, SPDat_Spell_Struct>`, checked
first when it is not empty. The feed's zone reload (`zone/zone_content_feed.cpp:62-71`) writes the re-read rows into
it instead of the shared mapping (`ReloadSpells` gets an overload that fills the map). Decision: option (b) of the
review. Reason: it keeps today's live spell behaviour (the feed's `feed_edit.quest` checks `#find spell 3` on the
server) in slice 2 at the cost of one empty-check per lookup, and it is deleted in slice 3c.

Decision: keep `ItemInstance`'s private copy in step 4 and refresh it in place (section 9.1). Reason: it never
dangles, it already protects every instance, and the change is local. Holding a reference instead saves memory per
instance and belongs with the memory work.

A spell lookup goes through one more pointer than today (the index), and an item lookup checks a small hash map
first when the delta is not empty. Tracy markers on `GetItem` and `SpellTable::operator[]` go in with slice 2 to
measure it.

### 7.4 Building and boot

`common/content_build.{h,cpp}`:

- `bool BuildItem(const ItemsRepository::Items& row, const ItemBuildRules& rules, Strictness s, EQ::ItemData& out,
  std::vector<Problem>& problems)`: the body of today's loop in `SharedDatabase::LoadItems(void*, ...)`
  (`common/shareddb.cpp:944`), moved out, plus the checks of section 6.2. `LoadItems(void*, ...)` calls it with
  legacy strictness.
- `ItemBuildRules`: the `Items:Disable*` rules and the old `variables` flags that `LoadItems` reads today
  (`:950-983`). World reads them **once at boot** and keeps them for the life of the process. `build_hash` is the
  FNV-1a of `sizeof(EQ::ItemData)`, `sizeof(SPDat_Spell_Struct)`, `format` and these values. Decision: changing an
  item build rule takes effect at the next world restart, which builds new segments under the new build hash;
  `#rules reload` and `#content apply` do not change it. Reason: items then never change outside a boot or a
  version, and an apply never has to rebuild a 193 MB base because a rule moved.
- `BuildSpell(fields, id, damage_shield_type, SPDat_Spell_Struct& out)`: today's `LoadSpellRow` (`:1671`) made
  public. World builds spell records from the feed payloads it already holds (split on `^`; the feed refuses `^` in a
  field), so spells are not read twice.
- `SegmentWriter`: writes base, delta and AA files with the header above, checks the body hash, renames.

**Boot, slices 2 to 3b** (items and spells not journaled yet): world builds both bases from the full tables at every
boot, as `shared_memory` does today, with version 0 and the boot's build hash, and writes `current` as
`0 0 <b>`. No reuse. Reason: without a journal nothing says whether the tables changed, and a restart must keep
picking up edits as it does today.

**Boot, from slice 3c**: the boot apply runs first (`RunApply`, inline).

1. It succeeds (a new version, or no change): the tables equal version N inside the apply's snapshot. If the segments
   for (N, build hash) are published and named by `current`, world reuses them. Otherwise it builds a base from the
   rows read in that snapshot and publishes them as (N, build hash).
2. It fails validation: the tables hold unapplied edits that are not valid. The feed serves the last applied version
   through `Restore` as today (`common/content_feed.cpp:1072-1110`). For the registry, world looks for the
   published segments of (journal version N, build hash):
   - present: use them; the GM sees "content not applied: <reasons>; serving version N".
   - absent (new build, or the shared memory folder was cleared), from slice 6: rebuild version N's records from
     `hs_content_history` (the row of each key at N, section 11) and publish them as (N, build hash).
   - absent, before slice 6 or when history does not reach N: world refuses to start and logs
     "content version N has no segments for build <b>, and the tables hold changes that fail validation:
     <reasons>. Fix the tables (or restore the segment folder) and start again."
   Table contents are never labelled with a version they do not match.

Decision: a new build hash does not make a new content version. Reason: the version names the rows; the pair
(version, build hash) names the segments, and both are in every file name, `current` and `#content status`.

Decision: retire `shared_memory` for items and spells. The binary stays one step longer, prints that world builds
them now, and exits 0, so launchers that still call it keep working. Reason: a base built outside world has no
version, and a base must match the journal. (`zone/sidecar_api/sidecar_api.cpp:92-102` calls it with a prefix; that
call goes too.)

Zones and world no longer build anything at boot: `Registry::OpenCurrent` waits up to 120 s for `current` (world may
still be building the base) and then maps it.

## 8. Apply and swap

### 8.1 World

The apply is split in two. Decision: the worker part touches no `Feed` member. Reason: `GetTransfer` and `SetState`
mutate the transfer cache and state that the main thread's `Answer` uses (`world/world_content_feed.cpp:158`).

`common/content_apply.{h,cpp}`:

```cpp
struct ApplyInput {
    Kind kind;                   // apply, check, check all, boot, undo, rollback, import-apply,
                                 // publish (hs-control, in the caller's transaction), adopt (a journal written elsewhere)
    std::string who, note;
    uint32 target_version;       // rollback
    Selection only;              // selective apply (owner's choice), empty = all
    ItemBuildRules rules;        // captured at boot
    bool feed_loaded;            // Feed::m_loaded at the time of the request (for the fail path)
    uint32 served_version;
};
struct ApplyOutput {
    bool ok; std::string message; std::vector<Problem> problems, warnings;
    State next; Changes changes;                       // ok
    std::optional<State> restored;                     // fail path at boot (Restore), after MarkResend
    std::shared_ptr<const Transfer> full;              // BuildTransfer(next, 0)
    Publish publish;                                   // set, version, build hash, manifest name
    AppliedVersion audit;                              // for the audit sink
};
ApplyOutput RunApply(Database& content_db, const ApplyInput& in);   // free function, any thread
```

`RunApply`, on the worker (`hs::content::Applier`, one thread, one `Database` to the content DB):

1. `Feed::EnsureTables` (DDL; outside any transaction).
2. The read phase in one snapshot (5.1): `ReadJournal`, `ReadSource`, SQL hashes, then `Plan` in memory, then the
   changed item rows, `damageshieldtypes`, the AA tables when any AA domain changed, and the reference id sets.
   `COMMIT`.
3. Build records and validate (section 6). On failure, stop: nothing is written. At boot (`!feed_loaded`) the fail
   path runs `Restore` and `MarkResend` here (both are static or free) and returns `restored`.
4. Write the delta (or a new base) and the AA file for version N, then the manifest.
5. One transaction: `WriteJournalBody`, `hs_content_meta`, `hs_content_versions`, `hs_content_history`. On failure,
   delete the files of step 4 and stop.
6. Replace `current`.
7. `full = BuildTransfer(next, 0)`.

`#content check` runs steps 1-3 and returns the problems and the change counts.

Two kinds serve management.md's hs-control (both built in slice 3a for the feed domains, extended by 3c for
segments):

- **publish.** hs-control runs `RunApply` itself (it links `common`), on its worker's connection, inside the
  transaction in which it has just written the change set's rows (as rollback does in section 11: the reads see
  its own writes). Steps 2-3 and 5 run in that transaction (step 5 without its own begin and commit: hs-control
  commits). Step 4 (segments) and step 6 do not run: hs-control writes no segment files. `ApplyOutput` goes back
  to hs-control, which commits and then tells world (`content.published`).
- **adopt.** World, on the Applier, when told of a version that another process journaled (hs-control's
  `content.published`, or a journal found ahead of what world serves). It runs `ReadJournal`, `ReadSource` and
  `Restore` in one snapshot, never `Plan`; its `Changes` are the rows above the version world served. Withheld fed
  rows (edited after the publish) are marked `resend` (`MarkResend`, fed rows only). From slice 3c it also builds
  the segments of the journal version: rows whose SQL hash equals the journal's come from the tables; a withheld
  server-only row comes from `hs_content_history` at that version (slice 6). Before slice 6, a withheld registry row
  leaves the registry on its previous version, and world reports "content version N needs an apply" to GMs and in
  `#content status`; the next apply or publish versions the row. Then `Feed::Adopt` on the main thread as for an
  apply. If the journal is not ahead of what world serves, adopt does nothing. It writes no audit row
  (hs-control wrote them in its publish).

This replaces management.md's earlier `Feed::Adopt(Database&)` on world's main thread: adopting now runs on the
worker like every other read of all content.

**Audit hook** (built in slice 3a, so management.md slice M3 can plug in): `hs::content::SetAuditSink(
std::function<bool(Database&, const AppliedVersion&, std::string& error)>)`. `RunApply` calls it in step 5, on the
worker, inside the journal transaction, for kinds apply, boot, undo, rollback and import-apply (not check, publish or
adopt). A sink that returns false fails the apply, so a version is never committed without its audit row. Step 4
without management logs a line; management.md's `common/hs_audit` writes the `content.*` action row (source `world`
or `system`) with the counts and changed keys, and the per-key before and after stay in `hs_content_history`
(section 11), linked by `content_version`.

On the main thread, `Feed::Adopt(ApplyOutput&&)`: `SetState(next)` (or `restored`), puts `full` first in
`m_transfers`; then world swaps its own registry version (world uses `GetItem` at character select), reloads skill
caps and zone names as today, sends `ServerOP_HailstoneContentVersion` to every zone, and starts
a `Content:ZoneAckSeconds` (default 15) timer for acks. (The audit sink already ran on the worker, above.) Unit test `ApplySplitTest`: `RunApply` against a test
database with no `Feed` instance created gives the same `next` and transfer bytes as today's `Feed::Apply`.

After it has posted the result, the worker runs the git export (section 12) and posts a second, informational result.

If world stops between steps 5 and 6, the boot apply finds `registry_version` behind the journal and builds the
segments of the journal version from the tables, which match it (no new edits) or, if they do not and fail, follows
the boot rules of 7.4.

### 8.2 World to zone messages

`ServerOP_HailstoneContentVersion` (`common/servertalk.h:820`) keeps its layout, plus `u64 build_hash` at the end.
The registry domains appear as bits 16-21 of `domains`. `spell_ids` stays for now, but zones take changed ids from
the version's segments (`SpellsChangedSince`), which is exact even for a zone that missed a message.

New, zone to world:

```
#define ServerOP_HailstoneContentTaken 0x47A6   // 0x47A7 is hailstone-native.md's guild invite; 0x47B0-0x47B3 management.md
struct ServerHailstoneContentTaken_Struct {
    uint64 set_id;
    uint32 version;      // the version the zone now plays by
    uint8  ok;           // 0: it stayed on its old version
    char   reason[200];  // why not, when ok is 0
};
```

World keeps each zone's version. A zone that has not acked the current version after `Content:ZoneAckSeconds` gets
the version message again, every `Content:ZoneAckSeconds`, and world logs it each time; `#content status` lists the
zones behind with their last reason. A zone that boots sends `Taken` for the version it opened.

`ServerHailstoneContentApply_Struct` (`common/servertalk.h:811`) grows:

```
struct ServerHailstoneContentApply_Struct {
    char   gm_name[64];
    uint8  action;          // 0 apply, 1 status, 2 check, 3 undo, 4 rollback, 5 history, 6 check all, 7 verify
    uint32 target_version;  // rollback
    uint8  domain;          // history
    char   key[64];         // history
    char   note[256];       // apply
    char   only[512];       // selective apply, if approved
};
```

World and zones already have to be the same build and restart together (content-feed.md, "Known limits").

### 8.3 Zone

`zone/zone_content_registry.{h,cpp}` (beside `zone/zone_content_feed.cpp`):

- `HandleVersion` (`zone/zone_content_feed.cpp:168`) calls `ZoneContentRegistry::Prepare(set, version, build)` when
  any registry domain or spells changed, or when the version moved without names (world restarted). `Prepare` maps
  the files, checks headers against the manifest, and builds the item overlay, spell index and AA maps. That takes
  milliseconds and happens between ticks. On failure the zone stays on its version, sends `Taken` with `ok = 0`, and
  retries every `Content:ZoneRetrySeconds` (default 10) until it succeeds or a newer version arrives.
- The swap point is right after `worldserver.Process()` in the zone loop (`zone/main.cpp:578`), before any entity
  runs (`:583`). `ZoneContentRegistry::SwapIfPrepared()`:
  1. keeps the outgoing `Pin` until this function ends;
  2. `Registry::SwapPrepared()`;
  3. runs the follow-ups (section 9) with the changed id lists;
  4. sends the feed notices (moved here from `HandleVersion`), so a client asks only after the zone plays by the new
     data;
  5. sends `Taken`.
- **Other domains at the swap.** `ZoneContentRegistry` has two kinds of zone hooks, so the other step 4 domains
  change in the same tick as items and spells:
  - prepare/swap pairs, for data that can fail to load: quest data (22) registers `hs::quests::data::Prepare` and
    `Swap` (quest-data.md 4.3). `Prepare` runs all of them after the registry's own; if any fails, every prepared
    state is dropped and `Taken` says `ok = 0`. Their `Swap` runs after `Registry::SwapPrepared()`, before step 3.
  - N1's `OnDomainChanged` hooks (kits 23, server policy 24, zone links on 5: hailstone-native.md), which until
    this slice ran in `ZoneContentFeed::Reload`, run in step 3 with the follow-ups. Slice 3c moves the call site;
    the hooks themselves do not change.
- From slice 3c the feed's `Reload` for spells (`zone/zone_content_feed.cpp:62-71`), the slice 2 overlay and
  `SharedDatabase::ReloadSpells` (`common/shareddb.cpp:1884`) are deleted.

The old version is unmapped when its last `Pin` goes: the zone's, plus any kept by Lua. In step 5, with several zone
threads in one process, each thread holds its own pin and swaps at its own tick boundary; the registry and its
mappings are shared by the process.

## 9. Live objects follow the change

### 9.1 Items

`ItemInstance::RefreshItemData(const ItemData& fresh)` copies `fresh` over the instance's own `m_item` allocation
(same address, so a `Lua_Item` made from the instance stays good), runs `ScaleItem()` again when the instance is
scaled or evolving (`common/item_instance.cpp:952`), and returns whether any byte changed.

At a swap with changed item ids `C` (or "all", after a new base):

- **Clients.** Walk every slot the inventory has (possessions, bags, the whole cursor queue
  (`common/inventory_profile.h:242`), bank, shared bank, trade) and each item's contents (bag contents and augments).
  Refresh each instance whose id is in `C`; for "all", compare bytes and refresh the ones that differ. Then
  `CalcBonuses()` (`zone/bonuses.cpp:61`) once per client, then `SendHPUpdate()`, `SendManaUpdate()` and
  `SendEnduranceUpdate()` (`zone/mob.h:848`, `zone/client.h:1098-1099`) so the bars show new maximums. Queue an item
  packet of type `ItemPacketTrade` for each changed top-level or bag slot (`Client::SendItemPacket`,
  `zone/inventory.cpp:3036`). For a changed augment the item holding it is sent.
- **The cursor.** Every queued instance is refreshed on the server, but a packet is queued only for the front of
  the queue (slot cursor). Reason: the client treats a cursor packet as replacing what its cursor holds
  (`src/net/game_connection_items.cpp:287-291`), so packets for queued items would put the wrong item on it. The
  others reach the client with their new data when the server promotes them (`Client::SendCursorBuffer`,
  `zone/inventory.cpp:966`).
- Packets go out at most `Content:ItemRefreshPerTick` (default 50) per client per tick from a per-client queue
  (`ClientContentQueue`, shared with AAs below), so a mass change does not flood anyone.
- **Open trades** that hold a changed item are cancelled, with a message to both players. Decision: a price or flag
  changing under an open trade is an exploit risk, and a cancel is cheap.
- **Bots:** the same inventory walk and `CalcBonuses()`.
- **NPCs and pets** whose loot or equipment names a changed id: `CalcBonuses()`. Corpses, merchants and parcels hold
  ids and need nothing.
- **Ground objects** (`Object::m_inst`, `zone/object.h:228`): refresh the copy; no packet.

Changes to stack size, lore or no-drop flags apply to items already held from then on; nothing is split or moved.
A retired item changes nothing for its holders.

### 9.2 Spells

- New casts use the new data at once, because every lookup goes through `Now()`. A cast already under way finishes
  with the new data.
- Running buffs keep the data they were cast with (plan, "Live content changes"). This is slice 7, sized as the
  largest slice of step 4:
  - `Buffs_Struct` (`zone/common.h:225`) gains `uint32 spell_version`, the version current when the buff landed
    (0 for a buff loaded from the database: it uses the current data). The struct stays trivially copyable, because
    pets copy buff arrays with `memcpy` (`zone/pets.cpp:475-480`).
  - The zone keeps `RetiredSpells`: for each spell id, the records replaced while a buff still used them, with the
    version each stopped being current. At a swap, for each changed spell that some buff in the zone uses with an
    older `spell_version`, the outgoing record is copied there (a private copy, so the old segment can go).
  - `const SPDat_Spell_Struct& BuffSpell(const Buffs_Struct&)` returns the retired record when the spell changed
    after `spell_version`, else `spells[id]`. Every buff site is converted to it: today there are 281 lookups of
    `buffs[i].spellid` in 17 zone files (grep `buffs\[[a-zA-Z_0-9]+\]\.spellid` in `zone/`: ticks, procs, runes,
    damage shields, focus, resists, dispels, stacking, fades, packets). Helpers that take a spell id and look it up
    again (`CalcSpellEffectValue`, `CalcBuffDuration`, the stacking check, the `IsXxxSpell` predicates reached from
    buff code) get an overload taking `const SPDat_Spell_Struct&`, and the buff paths call that.
  - A lint test (`tests/buff_spell_lint_test.h`, reading `zone/*.cpp`) fails on `spells[` followed by a buff's
    `spellid`, so new sites cannot slip in.
  - Decision: no thread-local override. Reason: one slot keyed by spell id would also redirect nested lookups of the
    same id for another buff, caster or target (AE, stacking), giving mixed data inside one buff.
  - A sweep once a minute drops retired records no buff uses.
  - A buff that is saved and loaded again (zoning, camping) takes the current data. Step 5's zone state carries
    `spell_version` and the retired records, so a seamless move keeps them.
  - The Hailstone client shows the feed's current spell line for an old buff (tooltip, description, duration
    display); only the server keeps the old data. Accepted: it is cosmetic and the buff fades.
- Until slice 7 lands (or for good, if the owner takes the cheaper option in section 17), a swap recalculates
  bonuses and sends stat updates for every mob with a buff of a changed spell, so stats always match the data in use
  and ticks use the new data. (Slice 7 is built and the owner chose A: this rule is gone.)
- Clients get the spell lines through the feed, as today.

### 9.3 AAs

- `ZoneDatabase::LoadAlternateAdvancementAbilities` (`zone/aa.cpp:1772`) is split: `BuildAlternateAdvancement(const
  AaData&, abilities, ranks)` reads the parsed rows, and `Zone::LoadAlternateAdvancement` (`:1713`) keeps the linking.
  A zone builds new maps in `Prepare` and replaces `aa_abilities` and `aa_ranks` at the swap. Before slice 5 the slice
  checks that nothing keeps an `AA::Rank*` or `AA::Ability*` across ticks; owned ranks are already kept by id.
- Changed abilities: those whose `aa_ability` row changed or that own a rank whose row, effects or prerequisites
  changed (domains 18-21).
- For each client: `CalcBonuses()` and the stat updates of 9.1; then, through the same per-client queue as items, the
  changed abilities only, each sent with the logic of `SendAlternateAdvancementTable` for one ability (`zone/aa.cpp:
  897-911`, split into `SendAlternateAdvancementAbility(aa_id)`); after the last one, `SendAlternateAdvancementPoints()`
  and `SendAlternateAdvancementStats()` once (`:995`, `:985`). Decision: only the changed abilities. Reason: the full
  table is hundreds of packets per client; the client replaces a known rank id (`src/game/alt_adv.h:144`).
- Bots: `CalcBonuses()`.
- An owned rank whose ability is now disabled stays in the database and gives no bonus.
- Decision: a cost change does not refund or charge points already spent. Reason: spent points are history; refunds
  are a GM action.
- `#reload aa` (`ServerReload::Type::AAData`, `zone/worldserver.cpp:4655`) is removed once this works, as the plan
  says for every `#reload` type whose data is live.

## 10. The client

Nothing in the client is needed for items and spells: item packets of type `0x67` replace in place, and spells come
through the feed. Stock EQEmu servers are not affected by anything in this design.

AAs need one small client change to be exact. Without it a rank that was disabled or that a class can no longer see
stays in the client's AA window until the next login, although the server refuses to train it. Proposed, for the
owner's approval:

- Capability bit **2**, `HAILSTONE_CAP_LIVE_TABLES = 1u << 2` (`common/hailstone_protocol.h`; client
  `src/net/handshake_packets.h:37`), set by both sides as bit 0 is. Bit 1 is hailstone-native.md's policy bit
  (`HAILSTONE_CAP_POLICY`).
- `OP_HailstoneContent` (`0x1441`) kind 5, **reset**: the 40-byte header, then `u32 tables` (bit 0: the AA table).
  `set` and `to` are the server's set and version; the other header fields are 0. The client clears
  `AltAdvState::table` (not the owned list) and takes the `OP_SendAATable` packets that follow. A zone sends it only
  to a client that has bit 2, only when an ability was disabled or its `classes` changed, and then queues the full
  table for that client (spread by the queue).

## 11. History, undo and rollback

- Every apply writes, for each changed key, the source row as read in the snapshot into `hs_content_history`. The
  first apply that journals a domain writes every row of it (the baseline), so any version since can be rebuilt. For
  the stock tables that is about 120,000 items and 40,000 spells, compressed in the content DB.
- The row of key K at version V is the latest history entry for K at or below V; none means the row did not exist;
  a delete entry means it was retired at that version.
- Writing a key back is per domain: this design's domains (16-21) and the feed's (1-5) write their source rows;
  a domain with a `DomainHandler` uses its `restore` (quest data 22: quest-data.md 5.5; policy and kits 6, 7, 23,
  24: hailstone-native.md "History and undo"). A journaled domain without a way back makes rollback refuse with
  its name.
- `#content rollback V`, on the worker, in one transaction:
  1. `EnsureTables` first (DDL commits implicitly, so never inside the transaction).
  2. `TransactionBeginStrict` (read-write, `REPEATABLE READ`). `Plan` against the journal on what this transaction
     reads; if the tables hold unapplied edits, roll back and refuse: "apply or revert them first".
  3. Write the rows of every key changed after V back as they were at V (`REPLACE`, or `DELETE` for rows that did not
     exist at V and were added after it; a row retired after V is re-inserted).
  4. Run the read phase, `Plan`, validation and segment building inside the same transaction (it reads its own
     writes and nothing committed by others after its first read).
  5. If anything fails (for example the old state names a spell retired since, and a strict rule refuses it), roll
     back the transaction and delete any segment files written: no table row has changed. Report why.
  6. Otherwise `WriteJournalBody`, meta, versions (kind 4, `rollback_to = V`), history, then `COMMIT`; then
     `current` and the transfer as in 8.1.
  Decision: write rows first in one transaction rather than building the rollback state in memory. Reason: hashes
  of server-only rows come from SQL (section 5), so the rows must be in the tables to hash the same way; the
  transaction keeps them invisible to others until everything passed. The cost is row locks on the restored keys for
  the few seconds of the build, acceptable for a rare action.
  The result is a new version N+1 with the content of V. Clients and zones take it like any other version.
- `#content undo` is `rollback <current - 1>`.
- History older than `Content:HistoryDays` (default 30) is deleted, except the newest entry of each key at or before
  the cut, so the oldest kept version can still be rebuilt. Undo is limited to that window.
- Multi-row keys (skill caps, AA effects, prerequisites) are written back as all their rows. A zone row in history is
  the full row, but only changes to its fed columns make a version.

Audit hook: `hs::content::SetAuditSink`, defined in section 8.1 and built in slice 3a (not here): called on the
worker inside the journal transaction, with the version, kind, who, note, counts and the changed keys. The history
table holds before and after for each key. Without management it logs a line; management.md's audit log (Logs DB)
plugs in with slice M3 and links to `hs_content_versions.version`.

## 12. Git export and import

Like `quests:export` and `quests:import` (`docs/server/quests.md`), for the journaled tables:

```sh
./bin/world content:export [folder] [--commit] [--message="text"]   # tables -> files
./bin/world content:import [folder] [path ...]                      # files -> tables; apply afterwards
```

- Folder: `hailstorm.json` `content.export_dir` (default `content/` beside the quests folder). Decision: its own
  git repository, never the quests repository. Reason: hs-control commits to the quests repository after every
  publish (management.md "Git export and history"), and two committers in one repository race on git's index lock.
  World refuses to auto-export (logged) when the folder is inside the quests repository.
- One file per journal key: `items/<id / 1000, 4 digits>/<id>.txt`, `spells/<id / 1000>/<id>.txt`,
  `damageshieldtypes/<spellid>.txt`, `aa_ability/<id>.txt`, `aa_ranks/<id>.txt`, `aa_rank_effects/<rank_id>.txt`,
  `aa_rank_prereqs/<rank_id>.txt`, `db_str/<type>/<id>.txt`, `base_data/<level>-<class>.txt`,
  `skill_caps/<class>-<skill>.txt`, `zone/<zoneidnumber>.txt`, `hs_client_policy/<section>/<name>.txt`,
  `hs_fellowship_kit_categories/<id>.txt`, `hs_fellowship_kits/<kit_id>.txt` (hailstone-native.md), and
  `CONTENT_VERSION` (set id and version). Quest data (22) is not here: it is exported with the scripts by
  `quests:export` as `quest_data/<name>.json` (quest-data.md 3.2).
- File format: one `column = value` line per column, in the table's column order; `\n`, `\t` and `\\` escaped; NULL
  written `\N`. Multi-row keys: one block per row, separated by a blank line. Decision: line per column gives readable
  diffs in git; JSON on one line would not.
- After each apply, and after each adopt of an hs-control publish, the **apply worker** exports the changed keys
  from the history rows of that version (no second read of the content tables) and, when `Content:AutoExport` is on and the folder is a git repository, commits. Git runs through
  `fork`/`execvp` with an argument array (`git -C <folder> add -A -- <paths>`, `git -C <folder> commit -F -`), never
  a shell; the message `content v<N>: <note> (<who>)` is written to git's stdin. Decision: no `system()` and no
  shell. Reason: the note is typed by a GM. A failed export or commit is logged and does not undo the apply.
- Import with no paths makes the tables match the folder exactly, in one transaction under the publish lock, and
  fails without changing anything on any unreadable or malformed file. With `common/hs_audit` present it writes one
  `content.import` audit row in that transaction. With paths (files or folders) it touches only those keys: the safe
  way to move one change set from a test world to live without overwriting other live edits. Import does not apply:
  the admin applies, so validation still decides.
- Moving a change set from a test world to live: export on the test world, pull, `content:import <folder> <paths of
  the change>` and apply (selective apply, if approved, narrows it further).

## 13. Rules

New category: `RULE_CATEGORY(Content)` in `common/ruletypes.h` (after `World`, `:327`; no such category exists yet).

| Rule | Default | |
|---|---|---|
| `Content:RegistryCompactPercent` | 25 | a delta past this share of its base makes the next apply write a new base |
| `Content:ItemRefreshPerTick` | 50 | item and AA packets per client per tick after a change |
| `Content:ZoneAckSeconds` | 15 | how long world waits for zones before reporting, and how often it resends to zones behind |
| `Content:ZoneRetrySeconds` | 10 | how often a zone whose `Prepare` failed tries again |
| `Content:SegmentKeepMinutes` | 10 | old segment files are deleted after this |
| `Content:HistoryDays` | 30 | history kept; undo reaches this far |
| `Content:AutoExport` | true | export (and commit) after each apply |

`World:ContentFeed` (`common/ruletypes.h:368`) still switches only what clients are offered. The registry, journal
and history work with it off.

## 14. Slices

Each slice builds, passes the unit tests (`tests/`, registered in `tests/main.cpp` and `tests/CMakeLists.txt`) and
the live tests listed, and leaves the server working. In step4-plan.md these are `R1`, `R2`, `R3a`, `R3b`, `R3c`,
`R4`, `R5`, `R5b`, `R6`, `R7`, `R8`. Dependencies on the other designs: R3a needs hailstone-native.md N1 (the domain
table, `ServerOnly`, `BuildBody` skip, `DomainHandler`); everything else here needs only earlier R slices. The new
playprobe verbs (end of this section) are built in N0 with the other designs' verbs.

### Slice 1: registry library

`common/content_registry.{h,cpp}`, `common/content_build.{h,cpp}` (`SegmentWriter` only), no game wiring.

Unit tests, `tests/content_registry_test.h`:

- `HeaderTest`: header round trip; each wrong field (magic, format, kind, set, record size, build hash, size) is
  refused; `SegmentWriter` refuses to rename on a body hash mismatch.
- `ItemOverlayTest`: base plus delta; the delta wins; a retired item is returned and flagged; a new id beyond the
  base's max is found; `NextItem` walks the union in id order.
- `SpellIndexTest`: base plus delta; a new spell id up to 45,000; `SpellSince`; `SpellCount`; retired flag.
- `ChangedSinceTest`: `ItemsChangedSince` and `SpellsChangedSince` for a zone one and several versions behind, and
  "all" across a new base.
- `PinTest`: a version stays mapped while a pin is held and unmaps when the last goes; deleting the file while it is
  mapped is harmless.
- `ManifestTest`: parse, missing delta line, unknown keys ignored, malformed refused, names carry the build hash.

Live test: none (nothing wired).

**Built** (branch `phase2/s4-r1`): `common/content_registry.{h,cpp}`, `common/content_build.{h,cpp}`,
`tests/content_registry_test.h` (the six tests above plus `AaTest`: AA body round trip, truncated and padded bodies
refused; and from the review `RepublishTest`, `SpellLimitTest`, `RetireTest`). Where it differs from sections 7.1-7.3, briefly:

- `current` is `<SharedMemoryPath>/content/current`, beside the set folders (it names the set).
- The item overlay maps id to `ItemSlot {rec, since, retired}`, not a bare pointer. Added accessors: `ItemSince`,
  `ItemMaxId`, `SpellBaseNumber`; `Version::Load(dir, manifest)` is public (`Registry::Prepare` uses it).
- `Registry` has a public constructor taking a root folder (tests make their own); `SetRoot`, `DropPrepared`,
  `HasPrepared`, `Prepared` added. Only `Registry::Instance()`'s `SwapPrepared` moves `Now()`; before its first swap
  `Now()` is an empty version (no items, `SpellCount() == 0`).
- The AA file is parsed into `AaData` at load and unmapped at once; only item and spell segments stay mapped.
- Readers also refuse: a header version that differs from the file name, a base whose `base_version` differs from
  its `version`, a delta lying over another base than the manifest's, an unsorted delta index or retired list, a
  `retired_count` that does not match the index, and bodies whose sizes do not add up. Bodies are still not hashed.
- `SegmentWriter` reads the temp file back (maps it, checks the header, hashes the body) and deletes it instead of
  publishing on any mismatch. A segment or manifest is published with `link` + `unlink`, so a name that exists is
  never replaced (7.1); the temp file is created fresh (`O_EXCL` after an `unlink`), never truncated. Only
  `current` is replaced by rename.
- Republishing a version (slices 2-3b: version 0 at every boot): `SegmentWriter::RemoveCurrent(root)`, then
  `Unpublish(0)` (manifest first, then the segments), then the segments and manifest, and `WriteCurrent` last.
  World does the first two before anything else at boot, before any zone it launches can start.
  `Registry::OpenCurrent` reads `current` again and retries `Prepare` every 250 ms until its wait runs out, so a zone
  that read the old `current` or manifest meanwhile (a file gone, or a body hash that differs from the manifest)
  ends on the new version. A zone process that finished loading before world began its rebuild keeps the old
  content until it restarts; world and zones restart together (content-feed.md, "Known limits").
- Spell ids are capped at `kMaxSpellId` (1,000,000) by the writer and the reader, so a damaged delta index cannot
  size the dense spell index; `Version::Load` turns `std::bad_alloc` and other exceptions into an error.
- `Registry::Instance()` is never destroyed (static destructors may still read `Now()`), and a registry that sets
  `Now()` clears it in its destructor. `Now()`'s empty version is never destroyed either.
- `Now()` is unpinned and for the thread that swaps. Other threads read through `Registry::Instance().Current()`.
  `SwapPrepared` keeps the outgoing version mapped for `kDefaultRetireKeep` (60 s, `SetRetireKeep`), released by a
  later `SwapPrepared` or `ReleaseRetired` (the owning loop may call it each tick), never by the swap that retired
  it. Pointers kept longer than that must hold a `Pin` or be refreshed at the swap (section 9).
- `ParseManifest` also refuses a file name of another kind, a delta or AA file of another version, a base newer than
  the manifest, and a line given twice; `#` comment lines are allowed.

### Slice 2: world builds, everyone reads through the registry

- `BuildItem` (legacy strictness only) and `BuildSpell` extracted; `LoadItems(void*, ...)` calls `BuildItem`.
- World builds both bases at every boot (version 0, no reuse; 7.4) and writes `current`. Zones and world call
  `Registry::OpenCurrent` instead of `LoadItems`/`LoadSpells` (`zone/main.cpp:360-367`, `world/world_boot.cpp:349`).
  `spells` becomes `SpellTable`, with the zone-private overlay; `SPDAT_RECORDS` becomes the `Now()` expression;
  `GetItem`/`IterateItems` become wrappers; `Lua_Item`/`Lua_Spell` hold pins.
- The feed's zone spell reload writes into the overlay (7.3), so live spell changes keep working as today.
- `shared_memory` prints its notice and exits 0; the `hotfix_name` variable code goes; the docker entrypoint and
  launcher scripts stop depending on it.

Unit tests: `BuildItemTest` (a repository row gives the same bytes as the old loop; the rules flags apply),
`BuildSpellTest` (a feed payload line gives the same record as `LoadSpellRow` on the DB row), `BaseImageTest` (the
items base body equals the old `shared_memory` image for the same rows), `SpellOverlayTest` (an overlay record wins;
an empty overlay is skipped).

Live test: boot the test server from scratch, edit an item's name in the DB and restart (the new name shows: no
stale reuse); run the existing quest tests (`docs/server/quest-tests.md`) and
`utils/content_feed/smoke/feed_edit.quest` and `feed_restore.quest`; `#find item`, `#summonitem 1001`, cast a spell
with the `cast` verb.

**Built** (branch `phase2/s4-r2`): `BuildItem`, `ItemBuildRules`, `BuildHash`, `BuildSpell`, `SplitSpellLine`,
`ReadBootSource`, `PublishBootVersion`, `WithdrawBootVersion` in `common/content_build.{h,cpp}`; `SpellTable` in
`common/spdat.h` and `common/spell_table.cpp`; world's `WorldBoot::BuildContentRegistry`; zones call
`OpenCurrent(120 s)`; `tests/content_build_test.h` (the four tests above; the old loop and `LoadSpellRow` are kept
there verbatim as the oracle); live test `utils/content_registry/smoke/` (`boot.sh`, `boot.quest`, `rename.sql`,
`restore.sql`). Where it differs, briefly:

- World reads `spells_new` itself in the feed's payload form (`SpellsNewRepository::GetSpellFileLinesById`) and
  builds through `BuildSpell`, instead of taking the feed's in-memory payloads: the feed's boot apply runs later and
  keeps its rows private. Spells are read twice at boot until R3a's snapshot.
- `SPDAT_RECORDS` is `(hs::content::SpellRecordCount())`, which returns `Now().SpellCount()`, so `common/spdat.h`
  does not include the registry header. `spells` is `extern const hs::content::SpellTable& spells`, bound to a
  `constinit` table that is never destroyed (static destructors still read it). The overlay is written through
  `hs::content::MutableSpells().SetOverlay(id, rec)`: a record equal to the version's is not added, one already in
  the overlay is replaced in place (pointers stay good), none is ever removed, and an id at or beyond `Count()` is
  refused (a new spell id needs a restart, as before). `ReloadSpells` fills a map; the zone clears deleted ids.
- A zone process started after an apply that changed spells: world remembers the spell ids its applies changed
  since it booted and names them when a zone connects (`WorldContentFeed::SendVersion`), and the zone reads them into
  its overlay. Before, a new zone mapped the file the running zones had patched. The boot apply's spell ids are
  remembered too: the base was read before it, so a spell saved between the two reaches the zones this way (a spell
  already in the base reads back equal and adds nothing). Not a fresh boot apply (the first of a set, every spell):
  an edit made during that one boot waits for the next apply.
- Failed reads are not empty tables. The base repositories' `All()` return an empty list when the query fails:
  `ReadSucceeded` counts the table when a read came back empty, and the build fails when the table has rows
  (`items`, `damageshieldtypes`, the four AA tables). Spells are read with `SpellsNewRepository::ReadSpellFileLinesById`,
  which reports a failed query. `ReloadSpells` returns -1 on a failed read, so the zone clears nothing.
- A `spells_new` text field holding `'^'`: `SplitSpellLine` is true only for exactly `kSpellLineFields` fields. The
  boot build skips such a row with a warning (the record stays zeroed, not shifted; the feed refuses the row too),
  and `ReloadSpells` names it in `unbuilt` so the zone keeps that spell as it is. The old loader read the columns
  and took the text as it was; remove the `'^'` from the text.
- World's first step at boot (`world/main.cpp`, after the config) is `WithdrawBootVersion`: `current` and every
  version 0 manifest go, so zones the launcher starts beside world wait for this boot's build instead of mapping the
  last one. `PublishBootVersion` also removes segments and manifests of other builds in set 0 (they cannot be
  current again, and a base is about 193 MB). The build runs after the rules load (it reads the item build rules);
  world refuses to start when it fails (before, world ignored a failed item load).
- The AA file is written from the four AA tables (the manifest requires it); zones still load AAs from the database
  until R5.
- The old `variables` flags (`disablelore`, ...) are read from world's `database`, whose variables are loaded.
  `shared_memory` read them through the content connection, whose cache was never loaded, so they had no effect:
  a server with one of them set to 1 now gets it.
- Rows the old loop handled badly: a negative item id is skipped with a warning (the old insert threw and stopped
  the load there), a spell id outside 0 to `kMaxSpellId` is skipped, a `damageshieldtypes` row for a spell that does
  not exist is ignored (the old code wrote past the table).
- `Lua_Item` and `Lua_Spell` always pin the current version, also when made from an instance's copy (it only keeps
  a version mapped a little longer).
- No Tracy markers: Tracy is not in the tree.
- Added `world content:build-registry` (builds and exits), for running zone commands without a world
  (`utils/scripts/build/linux-build.sh` used `shared_memory`). The sidecar no longer runs `shared_memory`.
- `.devcontainer/Makefile`'s `shared` target and the VS Code launch entry run `world content:build-registry`.
  Not changed here (outside this repository): the test server's `hst-setup` and Spire's launcher still run
  `bin/shared_memory`, which now prints its notice and exits 0; drop it from them (or run
  `world content:build-registry` where zones are started without world). The old `shared/items` and
  `shared/spells` files are unused and can be deleted.

### Slice 3a: the apply on a worker, feed only

`RunApply` / `Feed::Adopt`, `BuildTransfer`, `WriteJournalBody`, the snapshot read, the `Applier` thread, the
publish lock in the Applier, `Plan(force_bump)`, the `publish` and `adopt` kinds (feed domains only; segments come
in 3c), `WorldContentFeed::AdoptJournal()` (posts an adopt to the Applier; management.md M4a calls it), and the audit
sink hook. Domains are the feed's 1-5 plus whatever `DomainHandler`s are registered (hailstone-native.md 6, 7, 23,
24 if they landed); the registry is untouched.

Unit tests: `ApplySplitTest` (8.1), `JournalBodyTest` (body inside a caller's transaction; a rollback leaves no
journal row), `ForceBumpTest` (`Plan` with `force_bump` and no differences gives version + 1 and no rows),
`AdoptTest` (a journal one and two versions ahead of the served state gives the right `Changes`; a row edited after
the journal is withheld and marked `resend`; a journal not ahead does nothing), `PublishKindTest` (in a caller's
transaction: reads see its uncommitted writes; nothing commits until the caller does), `AuditSinkTest` (a sink
returning false leaves no journal row).

Live test: the feed smoke tests (`feed_edit.quest`, `feed_restore.quest`) unchanged; a login during an apply is
answered (playprobe logs in a second character while `#content apply` runs; it must reach the zone); a `mariadb`
client holding `GET_LOCK('hs_content_publish', 0)` makes `say #content apply` answer `being published` at once.

**Built** (branch `phase2/s4-r3a`): `common/content_apply.{h,cpp}` (`ApplyKind`, `ApplyInput`, `ApplyOutput`,
`AppliedVersion`, `SetAuditSink`, `RunApply`, `Applier`), `Plan(force_bump)`, `BuildTransfer`, `JournalSql`,
`Feed::WriteJournalBody`, `Feed::Adopt(ApplyOutput&&)` in `common/content_feed.*`; world's Applier, `AdoptJournal`,
`RequestApply`, `Process`, `Start`/`Stop` in `world/world_content_feed.*`; `tests/content_apply_test.h` (the six tests
above plus `BootRestoreTest`, `CheckKindTest`, `ApplierLockTest`, `ApplierThreadTest`, `JournalAheadTest`,
`SessionLostTest`, `WorkerThreadTest`); live tests in `utils/content_feed/apply/` (`publish_lock.sh`,
`login_during_apply.sh`, which proves the overlap from world's log, and `boot_under_lock.sh`). Where it differs from 8.1, briefly:

- `RunApply` works on an `ApplyStore` (begin/end of the read snapshot, journal and source reads, the journal
  transaction, `MarkResend`, the lock). `SqlApplyStore` is the database one and `RunApply(Database&, in)` wraps it;
  the unit tests use one in memory, as unit tests have no database. `Feed::WriteJournalBody` runs `JournalSql`'s
  statements, so the statements themselves are tested.
- `ApplyInput` also has `force_bump`, `lock_seconds`, `served_set` and `new_set_id`; `only` (R6) and `rules` (R3b)
  are not there yet. `ApplyOutput` has `changed`, `busy`, `error`, `withheld`, `restore_error`, the journal's version
  and row count (for the fail path's message); problems and warnings are strings until R3b; no `publish` (segments,
  R3c). A publish always bumps (`force_bump` implied).
- Kinds undo, rollback and import-apply are refused ("not built yet") until R6 and R8; check all is check until R3b.
  World already accepts the check, undo and rollback actions; the GM command gains only `[note]` (`#content check` is
  R3b's).
- `RunApply` logs nothing (it may run off the main thread): world logs its result, every problem and warning on the
  main thread. What `DBcore` or a domain handler logs on the worker goes to the console and the log file only:
  the worker calls `EQEmuLogSys::MarkWorkerThread()`, which keeps its lines from the GM say, console and Discord
  hooks (they send on the main loop's connections), and every thread writes the console and the file under one lock.
- The domain handlers' `read`, `validate` and `write` run on the worker with only the database they are given
  (`content_domains.h`, "Threads"); registration is boot-only, and world freezes the registry
  (`FreezeDomainHandlers`) in `WorldContentFeed::Start`.
- A journal ahead of what world serves (a publish world never adopted): `Feed::Adopt` measures an apply's changes
  from the served version, not from the journal the worker read (`ChangesSince`), so world and the zones reload
  every row in between; an apply with nothing new of its own answers "Content unchanged since the journal's
  version N ..., which this server now serves".
- `SqlApplyStore` notes the session (`CONNECTION_ID()`) with the lock, or with the snapshot for an adopt, and checks
  it at the end of the read phase and inside the journal transaction: a connection that `DBcore` opened again on the
  way (it does so without a word) lost the snapshot and the lock, so the apply fails with nothing written, restored
  or marked (at boot the feed then stays off until the next apply).
- The audit sink is called only when a version is written. Without a sink world logs `Content audit: version N
  (kind) by [who]: note` on the main thread. management.md slice M3 sets the sink (`common/content_audit`), adds
  `ApplyInput.actor` / `AppliedVersion.actor` (who asked, for the row), and adds `hs-control content:publish`, which
  live step "journal ahead of world" uses (`utils/control/smoke/journal_ahead.sh`).
- Adopt's `Changes` count changed and removed rows (added only for a set world did not serve); an adopt queued
  behind the apply that made its version is dropped by `Feed::Adopt` ("already served").
- Boot: when the publish lock is still held after 60 s, world adopts the journal instead (serves what the publish
  wrote, or the last applied version), rather than serving nothing.
- The worker's connection is its own (`content-apply`, the same database as `content_db`). If it cannot connect,
  applies run on the main thread on `content_db`, as before this slice.
- `ServerHailstoneContentApply_Struct` grew now (action numbers `HAILSTONE_CONTENT_ACTION_*`, `target_version`,
  `domain`, `key`, `note`); `only` comes with R6. World answers the GM by name through every zone, since the GM may
  have zoned while the apply ran.
- `Feed::Apply(Database&)` stays as `Adopt(RunApply(db, ...))` on the calling thread, without the lock.
- `hs_content_meta.applied_by` and `hs_content_versions` are not written yet (R3c); `who` and `note` reach only the
  audit sink. World console verbs are not added.

**Wave 2 loose ends** (slice W2F, branch `phase2/s4-w2f`), so the live tests above can pass:

- *Warnings in the log files.* The default log settings, and the test server's `logsys_categories`, send Warning
  lines to the console only, which Spire's launcher does not keep; `boot_under_lock.sh` looks for one ("adopting the
  journal instead"). `utils/content_feed/logsys_file.sh on|restore STATE` saves the `log_to_file` of Error (11), Info
  (53) and Warning (54), sets them to 1, and gives them back; `with_logsys_file.sh COMMAND...` wraps any live test in
  it (`RELOAD_LOGIN` plays `logs_reload.quest`, a GM's `#logs reload`, for processes already running).
  `boot_under_lock.sh` does it itself when `LOGSYS_SQL` is set. Reading the console instead was not possible: the
  launcher does not keep it.
- *A test hold for the overlap.* An apply of the test server's content takes about a second, so
  `login_during_apply.sh` could not log B in while one ran. `hailstorm.json` `{"testing": {"content_apply_hold_ms":
  N}}` (0, off, unless set; capped at 60 s) makes world's worker wait N ms with the publish lock held before each
  apply reads (`Applier::SetTestHold`; never the boot's `RunNow`, never an inline run, cut short by `Stop`). World
  logs `Content apply: TEST HOLD of [N] ms` at boot and `Content apply: TEST HOLD, this <kind> holds the publish
  lock [N] ms longer` at each held request (Info, which the database log settings always send to the file and the
  console). Without a content connection of its own world runs applies inline and holds none; it then logs that the
  key has NO EFFECT instead, and `login_during_apply.sh` says so. The key is read as a signed 64-bit integer;
  anything else (a string, a value above INT64_MAX) is ignored. A config key rather than a debug build switch: the
  test server runs the same RelWithDebInfo builds as a live server, and an environment variable does not reach
  world through Spire's launcher; the boot line and the line beside every held apply are what keep a key left in a
  live `hailstorm.json` from going unseen. `TestHoldTest` and `BootSettingsTest` cover it.
- *World's log file after boot migrations.* The backup before migrations (`DatabaseDumpService::DatabaseDump`) ended
  by loading the default log settings, which write no file, and world opens its file after the migrations, so a boot
  with migrations wrote no world log at all. The dump now holds an `EQEmuLogSys::SettingsGuard` for its whole
  run: it saves the settings first and puts them back on every return path (a dump to the console dismisses it and
  stays silenced, as upstream); `BootSettingsTest` covers the guard and the config key.

### Slice 3b: server-only domains, hashing, validation; check only

Domains 16 and 17 read and hashed, `Row.hashed` (`BuildBody` already skips them, N1), `kItemBuiltColumns`, `kItemColumnKinds`,
`RoF2::ItemWireLimits`, `kSpellIdEffects`, the row classes of 6.1, item and spell validation, retirement rules, and
`#content check` / `check all`. `#content apply` still applies the feed domains only; the new domains are not
journaled yet. `RULE_CATEGORY(Content)`.

Unit tests (`tests/content_feed_test.h`, `tests/content_validate_test.h`): `ServerDomainTest` (server-only rows never
appear in a body; a version with only them gives an empty delta), `HashedRowTest` (`Plan`, `Restore` and `Validate`
with hashed rows that have no payload), `ItemColumnsTest`, `ItemColumnKindsTest` (stock PEQ fixture),
`ItemWireTest`, `ItemValidateTest` (each rule of 6.2, pass and fail), `SpellValidateTest` (including
`kSpellIdEffects`), `RetireReferenceTest` (a delete of an id still named by an unchanged content row is refused, with
the table; a delete of an unreferenced id is a retirement), `BaselineWarnTest`.

Live test: `#content check all` on the stock database reports a count of warnings and no errors; `refuse.sql`
(gives item 1001 a `clickeffect` naming a missing spell) + `say #content check` → `expect-chat refused`; restore.

**Built** (branch `phase2/s4-r3b`): `Row.hashed`/`Row.hash`, `RowHash`, `HashedRow`, `Changes::Ids` in
`common/content_feed.*`; `common/content_validate.{h,cpp}` (row classes, findings, item column kinds, wire check,
item, spell and damage shield checks, `kSpellIdEffects`, reference sources, retirements, the hashing SQL);
`common/content_item_columns.cpp` (column accessors, generated by `utils/scripts/generators/item-column-accessors.py`
from `ItemsRepository`); `RoF2::ItemWireLimits()` in `common/patches/rof2.*`; `CheckRegistry` and the new
`ApplyStore` reads in `common/content_apply.*`; the boot baseline (`ReadBootSource`, `WorldBoot::BuildContentRegistry`,
`WorldContentFeed::SetCheckBaseline`); `#content check [all]`; an empty `RULE_CATEGORY(Content)`. Tests: the ten
named above plus `ReadFailureTest` and `ReferenceSqlTest` in `tests/content_feed_test.h` and
`tests/content_validate_test.h`, fixture `tests/fixtures/items_peq_sample.sql` (200 stock rows; 8 fail both classes,
11 more fail strict only, none fails legacy past a warning). Live test: `utils/content_registry/check/check.sh` (runs
`references.sql`, plays `check_all.quest`, applies `refuse.sql`, plays `refused.quest`, puts item 1001's saved
`clickeffect` back, deletes an item a loot table names and plays a `retire.quest` it writes, puts the row back, plays
`passed.quest`). Where it differs from sections 5 and 6, briefly:

- Domains 16 and 17 are read and hashed (`ItemHashSql`, `DamageShieldHashSql`) but not journaled. Instead world keeps
  the hashed rows read in the same snapshot as the items and damage shields the registry's version 0 is built from
  (`ReadBootSource`, so the baseline is exactly what is served) and a check classes item and damage shield rows
  against them as against a journal of one version: different is changed, new is added, gone is retired. The hash
  read is not needed to build: when it fails (or the connection was opened again mid-snapshot) world logs it, builds
  anyway, and checks every row as baseline (legacy). The boot's feed apply never reads items: its spells' reagent
  rule takes the item ids from the baseline (without one it reads `SELECT id`, and a failure of that only skips the
  rule, with a warning). The check's answer counts added, changed and retired since boot, rows checked and the time
  the check took. R3c replaces the baseline with the journal.
- Spells (domain 2) are checked on every kind that plans (apply, publish, boot, check), classed against the feed
  journal; a fresh set is baseline. So an apply (or a boot) whose changed spell names a missing item or spell is
  refused from now on; items and damage shields are read only by the registry's boot build and the checks.
- One table, `ItemColumnKinds()` (191 built columns with their kind and range), stands for both `kItemBuiltColumns`
  (`ItemBuiltColumns()` derives from it) and `kItemColumnKinds`. It and the checks live in `content_validate.cpp`, not
  beside `BuildItem`; `BuildItem` is unchanged (legacy rows are still built exactly as before).
- "Exact" has two ranges. A strict row must fit the record field's own type, signedness included (`reqlevel` -1
  would serve as 255, `delay` -50 as 206: refused), except a documented -1 "none" sentinel (`skillmodtype`,
  `booktype`, `herosforgemodel`, `charmfileid`; 131k stock rows of `skillmodtype` hold it). A legacy row only warns
  past the field's width read signed or unsigned (-2^(N-1)..2^N-1), so the same-width sign changes stock rows hold
  (negative `casttime` or `clairvoyance`, `material` -1) cost no warning, but are refused once the row changes. The
  wire check reads each RoF2 field by width. Parsed (`combateffects`) follows `Strings::IsNumber`: digits with an
  optional `-`, no spaces.
- `ItemWireLimit` carries a setter as well as a getter, so `ItemWireTest` sets each field to its edge and one past it.
  The lint reads `rof2.cpp` from the source tree.
- `ReadReferences` reads plain columns with `IN (...)` inside the snapshot; list columns are split on `|` and the
  quest JSON arguments (`$.item`, `$.items`, `$.spell`) parsed in C++, not with `JSON_VALUE`. A table that does not
  exist (kits or quest data not landed) is skipped. Spell references also come from the next state's spell payloads
  (reagents, `RecourseLink`, `kSpellIdEffects` slots) and `aa_rank_effects`. Every query is built by `ReferenceSql`
  and `AaRankEffectsSql`; `utils/content_registry/check/references.sql` lists them all (a unit test keeps it in step)
  and the live test runs it on the real schema.
- The container rule (6.2, last item) compares a changed row with the record the registry serves now
  (`ApplyInput::served_item`), as no container is journaled yet.
- A refused check answers `Content check refused: N problems: ...` (the first 20), plus the warning count; every
  problem and warning goes to world's log. A check whose read failed (or lost its session) answers `Content check
  failed: <error>`: nothing was judged. `#content apply` and the feed's own answers are unchanged.
- `RULE_CATEGORY(Content)` is added empty: each rule of section 13 comes with the slice that reads it (3c onward).
- Retired ids are reported (refused while named), but nothing flags them yet: retirement flags in segments are 3c.

### Slice 3c: segments, swap and acks; spells and items live on the server

Journaling of domains 16 and 17, delta and new-base writing, the boot rules of 7.4, the new tables (without history
rows yet), zone `Prepare` / `SwapIfPrepared` with retries, the zone hooks of 8.3 (prepare/swap pairs; the N1
`OnDomainChanged` call site moved to the swap), `ServerOP_HailstoneContentTaken`, world's ack report and resends,
segments built by the `adopt` kind (8.1), the interim spell rule (9.2). `ReloadSpells`, the overlay and the feed's
zone spell reload deleted.

Unit tests: `CompactTest` (crossing `RegistryCompactPercent` writes a base and an empty delta), `BootRuleTest`
(success reuses or builds; failure with segments present serves them; failure without segments before slice 6
refuses to start), `AckTest` (a zone behind gets the version again).

Live test, `utils/content_registry/smoke/`:

- `items_edit.sql`: rename item 1001 to `Registry Test Cap` and raise its `hp` by 50; insert a new item with id
  1040000 named `Registry Test Item`; insert a new spell with an id the table lacks (for example 44994).
- `server_edit.quest`:
  ```
  say #summonitem 1001
  say #find item 1040000
  expect-chat no items
  say #content apply registry smoke
  wait 10
  expect-chat zones took it
  say #find item 1040000
  expect-chat Registry Test Item
  say #summonitem 1040000
  expect-item 1040000
  say #find spell 44994
  expect-chat Registry Test Spell
  expect-spell-name 44994 Registry Test Spell
  say #nukeitem 1040000
  expect-no-item 1040000
  ```
- `items_restore.sql` (puts 1001 back, deletes 1040000 and spell 44994: retirements) + `server_restore.quest`
  (`#content apply`; `#find item 1040000` → `expect-chat (retired)`; `say #summonitem 1040000` →
  `expect-chat retired`).
- The feed smoke tests still pass (spells now go through the registry).
- Restart world and zones with nothing changed: `#content status` shows the same version and "segments reused".

**Built** (branch `phase2/s4-r3c`): `common/content_publish.{h,cpp}` (`WriteRegistrySegments`: a cumulative delta
over the last published version, or a new base past `RegistryCompactPercent`; `ReadPublishedManifest`,
`PruneSegments`, `RegistryChangedAfter`, `RegistryItemIds`); `common/content_acks.{h,cpp}` (`ZoneAcks`);
`LoadPublished` / `FindPublished` in `common/content_registry.*`; `ReadAaTables` in `content_build.*`;
`hs_content_versions`, the new `hs_content_meta` columns, `VersionSql`, `RegistryNoteSql` in `content_feed.*`; the
registry steps of `RunApply` (`PlanRegistry`, `ReadRegistry`, `WriteRegistry`, `DropRegistry`, `FinishRegistry`) and
`ApplyOutput::registry` / `server_changes` in `content_apply.*`; `WorldContentFeed::Boot` (world refuses to start
when it is not ready), the ack report, resends and `#content status` lines in `world/world_content_feed.*`;
`common/content_swap.{h,cpp}` (`ZoneSwap`, `VersionNotice`: the prepare, retry, merge and swap order, without the
zone); `zone/zone_content_registry.{h,cpp}` (`Offer`, `SwapIfPrepared` at the main loop's tick boundary, retries every
`ZoneRetrySeconds`, `OnPrepareSwap` pairs, `ServerOP_HailstoneContentTaken`, the interim spell rule); retired ids
refused by `SummonItem` (except where it gives back an item the player held: a transformation or detransformation
mold, a cursor item dropped on a trade slot with no partner; `Client::m_summon_held`) and client `CastSpell`, marked `(retired)` by `#find item` and `#find spell`. Deleted: the
zone spell overlay (`SetOverlay` ...), `SharedDatabase::ReloadSpells`, the boot baseline (`server_baseline`,
`SetCheckBaseline`). Rules `Content:RegistryCompactPercent` (25), `ZoneAckSeconds` (15), `ZoneRetrySeconds` (10),
`SegmentKeepMinutes` (10). Tests: `CompactTest`, `BootRuleTest`, `AckTest`, `StaleBootTest`, `UnmappedTest`,
`RefusedApplyTest`, `SwapTest`, `VersionRecordTest` in
`tests/content_segments_test.h`; the R3b tests moved from the baseline to the journal. Live tests (written, not run
yet): `utils/content_registry/smoke/server.sh` (`items_edit.sql`, `server_edit.quest`, `items_restore.sql`,
`server_restore.quest`), `restart.sh` (`restart.quest`), and `boot.sh` updated (any set and version; the files the
manifest names). Where it differs from the text above, briefly:

- The registry version is at or below the content version: a version that changed none of domains 2, 16, 17 writes
  no segments and plays by the last published ones (zones are still told, and swap nothing). The version notice
  carries `registry_set`, `registry_version` and `build_hash` besides the content version.
- Segments are written before the journal transaction, the manifest only after it commits (a manifest is the
  publish); a failed commit removes that version's files. `current` and `hs_content_meta.registry_version` /
  `build_hash` are written after the commit, outside the transaction (the files are the record).
- Reuse at boot: a published manifest of this build at or below the committed version, with no row of 2, 16 or 17
  journaled after it, whose segments map. A failed boot apply serves only those (never older segments under a newer
  content version); with none, world logs "content version N has no segments for build B" and exits. Segments that do
  not map are built again (new bases) when the tables are valid. A build first removes any files of its own version
  without a usable manifest (left by a run stopped between the segments and the manifest).
- Zones count as current at a content version only at the registry segments world named with it
  (`ServerOP_HailstoneContentTaken` carries them); an apply that moves only the registry (it publishes what an earlier
  one could not) sends the version message again. Ack, report and retry deadlines use a monotonic 64-bit clock.
- A refused apply or adopt reports no registry outcome; one whose segments are written but not published leaves the
  served version in place and `#content status` names the problem (replaced by the next apply).
- Adopt builds segments for the journal it serves, unless a withheld row (edited after the publish) is in 2, 16 or
  17: then the registry stays on the last published version ("stale") and world logs that the version needs an apply
  (until R6 gives the withheld rows' old payloads).
- A full build (no previous version) cannot know the records of ids retired before it: they are counted
  (`lost_retired`, a warning) and stay unknown until R6's history (R6: known for ids retired after history starts).
- `content:build-registry` now runs the boot apply. `PublishBootVersion` / `ReadBootSource` remain for the tests;
  world no longer calls them.
- `hs_content_versions` is emptied when a new set starts (versions restart at 1). Rows of kind 1 (apply), 2 (boot),
  5 (import), 6 (publish); undo and rollback come with R6.
- A check's answer reads "Items and spell server data: X added, Y changed, Z retired" (against the journal).
- The interim spell rule calls `CalcBonuses` on the client, bot, merc or NPC classes (`Mob::CalcBonuses` is
  protected).
- The live test inserts spell 44994 as a copy of spell 3 and expects `Item ID 1040000 not found` (the real answer)
  before the apply, where the text above has `no items`.

### Slice 4: items in play follow

`ItemInstance::RefreshItemData`, the walks of section 9.1, the per-client packet queue, the cursor rule, the stat
updates, the trade cancel.

Unit tests: `RefreshItemDataTest` (same address after refresh; scaled item rescaled; "changed" is false for equal
bytes), `CursorRefreshTest` (two instances queued on the cursor: both refreshed, one packet queued, for the front).

Live test, `items_live.quest` (needs the new verbs below):

```
say #summonitem 1001
equip 1001 2
expect-item-name 1001 Cloth Cap
mark-stat max_hp
# items_edit.sql has run: name of 1001 changed, hp raised by 50, not applied
say #content apply
wait 10
expect-item-name 1001 Registry Test Cap
expect-stat-delta max_hp 50
```

`cursor_live.quest`: `say #summonitem 1001` twice (one on the cursor, one queued), apply `items_edit.sql`,
`expect-item-count 1001 1` (the client holds only the front), `expect-item-name 1001 Registry Test Cap`, then
`equip 1001 2` (auto-inventories the front; the server promotes the queued one), `expect-item-count 1001 2`,
`expect-item-name 1001 Registry Test Cap` (both). Then `say #nukeitem 1001`, `items_restore.sql` and the reverse.

**Built** (branch `phase2/s4-r4`): `ItemInstance::RefreshItemData` (`common/item_instance.*`; a scaled item is scaled
again into its existing scaled copy, and a change of `CharmFileID` turns scaling on or off as `Initialize` would); `InventoryProfile::ForEachTopLevel` (worn, personal, bank, shared bank, trade,
then the whole cursor queue); `common/item_refresh.{h,cpp}` (`RefreshTree`, `RefreshInventory`, `ClientContentQueue`);
`ZoneSwap::Swapped::changed_items` / `all_items` (`common/content_swap.*`); in `zone/zone_content_registry.cpp`
`FollowItems` at the swap (clients, trade cancel, bonuses and bars, bots, NPCs, ground objects through the new
`Object::GetItemInstance`) and `SendOwedPackets` at every tick boundary; rule `Content:ItemRefreshPerTick` (50). Tests:
`RefreshItemDataTest`, `CursorRefreshTest`, `InventoryWalkTest`, `AllTest`, `QueueTest` in
`tests/item_refresh_test.h`; `SwapTest` checks the changed items. Live tests (written, not run yet):
`utils/content_registry/smoke/items.sh` (`cap_edit.sql`, `items_live.quest`, `cap_restore.sql`,
`items_live_restore.quest`, then `cursor_live.quest` and `cursor_live_restore.quest` the same way), and `mold.sh` for
wave 4's manual check of R3c's `m_summon_held` (a retired blade through a transformation mold; the combine is by hand).
Where it differs from the text above, briefly:

- A changed bag is sent whole (its packet carries the contents); otherwise each changed content is sent at its own
  bag slot, and an item whose augment changed at its own slot. A cursor bag is always sent whole at the cursor.
- Trade slots are refreshed but not queued: the cancel gives the items back with their own packets. The cancel runs
  on both sides as each player's own cancel would (`FinishTrade(self)`, `Trade::Reset`, `OP_CancelTrade` with the
  player's own id so the window closes, `OP_FinishWindow`/`2`), with a red line saying why. A trade with an NPC is
  cancelled the same way.
- The queue is keyed by character id and checked against the entity id (a character that zoned out and back is
  dropped: it loaded at the new data). Packets wait while the client is still zoning in. The slot is read when the
  packet goes, so what is sent is what the server holds then; an emptied slot is skipped.
- `CalcBonuses` and the bars go once per client that held a changed item or had a trade cancelled, after the cancel.
- NPCs and pets: their loot list (item and augment ids; the equipment array mirrors it). Mercs hold no items.
- Evolving items need nothing beyond the refresh: this code keeps no derived copy for them (only scaling does).
- The live tests use `cap_edit.sql` / `cap_restore.sql` (item 1001 only) instead of `items_edit.sql`, so they do not
  add or retire item 1040000 and spell 44994; the reverse is `items_live_restore.quest` and `cursor_live_restore.quest`.
  `items_live.quest` starts with `#nukeitem 1001` so a rerun starts clean.
- Both live scripts need an empty cursor (RoF2 drops a cursor packet while its cursor is full). `mold_before.quest`
  equips the blade (made wieldable by any class in `mold_edit.sql`) before it summons the mold. The restore quests
  apply before their `stop-on-fail`, so a failed edit quest cannot leave the registry on test data.
- Not covered by any test yet: the trade cancel (both sides, coin, NPC partners, the client's echoed
  `OP_CancelTrade`) and the bot, NPC/pet and ground-object follow-ups. A live test needs playprobe verbs that hold a
  trade open, drop an item or read a pet's equipment (a client change, for the owner to approve), or two sessions.

### Slice 5: AAs

Domains 18-21, the AA file, `BuildAlternateAdvancement`, the swap, per-ability resends through the queue, AA
validation (including the `db_str` warning), `#reload aa` removed.

Unit tests: `AaFileTest` (write and parse), `AaValidateTest` (chain, cycles, foreign ranks, timers, prerequisites,
journaled delete refused, spell-id effects), `AaBuildTest` (the built maps equal what the old loader built from the
same rows), `AaResendTest` (only changed abilities are queued; points and stats once, after them).

Live test, `aa_edit.sql` (raises the cost of rank COST_RANK, one the probe character's class can see and does not
own, from 3 to 4; and raises by 100 the `base1` of the max-HP effect of rank HP_RANK, one the character owns; the
script names both ranks) and `aa_live.quest`:

```
say #grantaa
mark-stat max_hp
expect-aa-cost COST_RANK 3
say #content apply
wait 10
expect-aa-cost COST_RANK 4
expect-stat-delta max_hp 100
```

Slice 5b, only with the owner's approval: capability bit 2 and the reset kind 5, server and client, and
`expect-no-aa RANK` after disabling an ability.

**Built** (branch `phase2/s4-r5`): `common/content_aa.{h,cpp}` (the hashing SQL of domains 18-21 and `ReadAaHashes`,
read with domains 16 and 17 by `ReadServerHashes`; `AaJournaled`, `AaChangedAfter`; `AaForState`, the rows a version
holds; `HistoryAa`; the rules of 6.4 as `CheckAa` and `CheckAaDeletes`; `AaChangedAbilities`); domains 18-21 in
`RegistryDomain`, `kRegistryDomains` and `RegistryChangedAfter` (`common/content_publish.*`); in `RunApply` the AA
validation in `CheckRegistry`, the AA file built in `ReadRegistry` whenever an AA row changed since the version it
lies over (else the older file is written again), held and withheld AA rows from history, history rows of 18-21 read
with their SQL hash (`AaHashExpr`, so the "hashed in SQL without a hash" fallback is gone), `RegistryOutcome::aa_rebuilt`
and "AA rows: ..." in a check's answer; `AaDataFromRows` in `common/content_build.*`; `zone/aa_build.{h,cpp}`
(`AA::BuildAlternateAdvancement` and `AA::LinkAlternateAdvancement`, the old loader's reads and links over the AA
file's rows; `ZoneDatabase::LoadAlternateAdvancementAbilities` deleted, `Zone::LoadAlternateAdvancement` builds from
`Now().Aa()`, `Zone::SetAlternateAdvancement`); `Client::SendAlternateAdvancementAbility` (one ability of
`SendAlternateAdvancementTable`); in `zone/zone_content_registry.cpp` the AA maps staged at the prepare, swapped in,
`FollowAa` (bonuses and bars, the changed abilities queued per client, bots' bonuses) and the queue's AA entries in
`SendOwedPackets`; `ClientContentQueue::AddAbilities` with kinds `AaAbility` and `AaPoints` (`common/item_refresh.*`);
`#reload aa` removed (`ServerReload::IsLiveContent`: `GetTypes` leaves it out, the type number stays; `#reload aa`
answers that AAs change with `#content apply`; `EntityList::SendAlternateAdvancementStats` deleted). Tests: `AaFileTest`,
`AaValidateTest`, `AaBuildTest`, `AaResendTest` in `tests/content_aa_test.h`. Live test (written, not run yet):
`utils/content_registry/smoke/aa.sh` (`aa_setup.sql`, `aa_setup.quest`, a rank granted in the player database,
`aa_edit.sql`, `aa_live.quest`, `aa_restore.sql`, `aa_live_restore.quest`). Slice 5b is built separately (below). Where it
differs from the text above, briefly:

- Hashes: `aa_ability` and `aa_ranks` per row over all their columns, as items; a rank's effects (key `rank_id`) as the
  MD5 of the `GROUP_CONCAT` of each row's MD5 in `slot, effect_id` order, its prerequisites in `aa_id, points` order.
  History reads them with the same hash as a correlated subquery.
- The AA file is built from the rows the version holds (`AaForState`): table rows of keys the version holds live,
  held keys (selective apply, or rows edited after an adopt or a failed boot) from history, new rows not in a selection
  left out. A journal from before R5 (no AA rows) takes the tables as they are, as before.
- Validation: rules are judged at their rows' class (added and changed strict, baseline a warning, unchanged only with
  `check all`); a chain at the strictest of its ability and the ranks on it, so a changed rank that makes an unchanged
  ability's chain loop is refused. A chain ends at -1 or 0; a disabled ability's chain is not walked. A rank on two
  enabled abilities' chains is told on both, judged when either ability (or a rank on either chain) is, at the
  strictest of them, whichever has the lower id. Missing `db_str` rows are warnings for added and changed rows (and
  with `check all`) only, not at the baseline; each sid is checked against its own string type (title 1, upper hotkey
  2, lower hotkey 3, description 4). Deleting an applied ability or rank is refused; removing all of a rank's
  effects or prerequisites (their key) is an ordinary change, but AA rows zones build no maps from (no enabled ability,
  no ranks, no effects or no prerequisites left, the old loader's refusals) are refused when the change touched
  journaled AA rows (a warning at the baseline).
- Zones: the changed abilities are the difference between the outgoing and incoming versions' AA files
  (`AaChangedAbilities`), exact for a zone that missed versions, rather than the domains named. The new maps are built
  when the version is offered (`ZoneContentRegistry::Offer`, between ticks) and swapped in at the tick boundary; a
  retry that prepares and swaps in one call builds them at the swap. Not a prepare/swap pair: the registry decides
  whether AAs changed, whatever domains the message names. Rows that build no maps (a guard: validation refuses them) leave the zone
  its old maps, and nothing is resent.
- An ability counts as one entry against `Content:ItemRefreshPerTick` (one or two `OP_SendAATable`); the points and
  exp bar (`AaPoints`) are queued once and always stay behind every ability queued.
- The live test makes its own AA (ability and ranks 49990/49991) instead of picking stock ranks, and grants the owned
  rank in the player database (`MARIADB_PLAYER`): `#grantaa` needs a target and playprobe cannot target itself, and the
  stock rows a class can see differ per database. `aa_live_restore.quest` disables the test ability and checks its
  bonus goes (-150 max HP); the ability stays in the table, disabled.

**Slice 5b built** (branch `phase2/s4-r5b`, server half; the client half is R5bC): `HAILSTONE_CAP_LIVE_TABLES`
(bit 2) in `HAILSTONE_SERVER_CAPS`, so every Hailstone Server world offers it, and in `HAILSTONE_CLIENT_CAPS_KNOWN`;
`HAILSTONE_CONTENT_KIND_RESET` (5) and `HAILSTONE_CONTENT_RESET_AA` (bit 0) in `common/hailstone_protocol.h`;
`Feed::Reset(set, to, tables)` builds the 44-byte packet (the header with the feed's set and version, from and the
piece fields 0, then `u32 tables`); `ZoneContentFeed::SendReset` sends it only to a client with bit 2;
`AaNeedsTableReset(before, after)` in `common/content_aa.*`; `ClientContentQueue::AddTableReset` and kind `AaReset`
(`common/item_refresh.*`); in `zone/zone_content_registry.cpp` the stage and the swap decide the reset with the changed
abilities, and `FollowAa` queues a bit-2 client the reset, every ability the zone has (ascending) and the points,
any other client the changed abilities as before. Test: `AaResetTest` in `tests/content_aa_test.h`. Live test
(written, not run yet): `utils/content_registry/smoke/aa_reset.sh` (`aa_reset.quest`, `aa_reset_back.quest`, with
`aa_setup.sql`/`aa_restore.sql`). Where it differs from section 10, briefly:

- A reset is needed for more than a disabled ability or changed `classes`: also an ability gone, its first rank moved,
  a rank off its chain, a bit taken from `races`, `deities` or `drakkin_heritage`, `status` raised, `category` changed
  (shroud abilities hide outside a shroud) or a rank's `expansion` changed: every edit after which the zone sends
  nothing for a row the client may hold. Widening (a bit added, an ability enabled again or added) needs none.
- The reset is a queue entry, not sent at the swap: it goes when the client has finished zoning in, in order with the
  rest of its queue. AA entries still waiting are dropped (they would go before the reset and be cleared by it); item
  slots keep their places.
- With the feed off the header's `set` and `to` are 0 (a registry swap needs the feed, so this does not happen today).
- A client between zones at the swap is in no zone's client list, and the Hailstone client keeps its AA table across
  zones (it asks for one only when it is empty), so no zone would reset it. World passes the zone the content version
  the client's zoning hello named (`hailstone_content`, with `hailstone_zoning`, in `ServerZoneIncomingClient_Struct`;
  `GetAuth` hands both to the `Client`). At zone-in (`ZoneContentRegistry::ClientZonedIn`, after the feed notice) a
  bit-2 client that zoned here is queued the reset, every ability and its points when `AaZoneInNeedsReset` says its
  table may be stale: its version is below the zone's floor (the content version of the zone's last AA reset, or the
  first version the zone played by, which it cannot see past) or above the zone's version (another set). A login from
  character select asks for its table in full. Left open: a client that synced its feed to the new version and left
  its zone in the one tick between the swap and its queued reset going out; a set started again by hand at the very
  version the client holds.
- `enabled` counts only as 1 (`AaEnabled`, the zone builder's rule) in `AaNeedsTableReset` and `CheckAa`, and
  `CheckAa` refuses any other value than 0 or 1 on a judged row (a warning on a baseline row): before, 2 passed
  validation as enabled while zones dropped the ability without a reset.

### Slice 6: history, undo, rollback, audit hook

The history writes (also inside hs-control's `publish` kind), baseline, retention, `#content undo`, `rollback`,
`history`, the `restore` dispatch to `DomainHandler`s, the history rebuild at boot (7.4) and in `adopt` (8.1).
Selective apply, if the owner approves it. (The audit sink is slice 3a.)

Unit tests: `HistoryTest` (row at version V, including retired and never-existing rows), `RollbackPlanTest` (the
writes for rolling back to V; refused with unapplied edits; **a rollback whose old state fails validation changes no
table row and writes no journal row**), `RetentionTest` (the newest entry before the cut stays), `BootRebuildTest`
(failure without segments rebuilds version N from history; the records equal the original segments), and if
approved `SelectiveApplyTest` (unselected dirty rows stay dirty and unjournaled).

Live test, `rollback.quest`: run `items_edit.sql`, apply, check the new name; `say #nukeitem 1040000`;
`say #content undo`, wait, `expect-item-name 1001 Cloth Cap`, `expect-stat-delta max_hp -50` (marked after the
apply), `#find item 1040000` → `expect-chat (retired)`. `say #content history 16 1001` → `expect-chat` the two
versions.

Built (slice R6): `common/content_history.{h,cpp}` (row JSON, packing, the generic table reads and restores, the
rollback plan, retention, selections, `#content history` text), the history store calls on `ApplyStore` /
`SqlApplyStore`, undo / rollback / selective apply / the history rebuilds in `RunApply` (`common/content_apply.cpp`),
`hs_content_history` and `hs_content_meta.history_from` in `Feed::EnsureTables`, `#content undo`, `rollback`,
`history`, `apply only` and `check only` (zone command, servertalk `only`, world), rule `Content:HistoryDays`
(default 30), the `history` / `restore` / `payload` hooks of domains 6/24 (client policy), 7 and 23 (fellowship kits)
and 22 (quest drafts: `history`, `restore`, `keep`). Unit tests: `HistoryFormatTest`, `HistoryTest`,
`RollbackPlanTest`, `RestoreDispatchTest`, `RetentionTest`, `BootRebuildTest`, `AdoptRebuildTest`,
`SelectiveApplyTest`, `GroupSelectTest` in `tests/content_history_test.h` (history in memory: the SQL of
`SqlApplyStore`'s history calls is only exercised live). Live test (written, not run yet):
`utils/content_registry/smoke/rollback.sh` (`items_edit.sql`, `rollback.quest`, then SQL checks that every `row_data`
reads back through `UNCOMPRESS()` as JSON and that item 1001's history holds the apply and the undo; `items_restore.sql`
and `server_restore.quest` when it fails). Where it differs from the text above, briefly:

- History rows are written inside the journal transaction, read from the tables again there (in batches of 500 keys)
  and checked against the journal's hash of the row (the SQL hash for 16 and 17, the rebuilt payload for the fed
  domains, the hook's payload or the JSON's hash for handler domains); a row edited while the apply ran fails the
  apply ("changed while the apply ran"), it is never put in history under a version it is not.
- `row_data` is the source row(s) as JSON (`[ {column: value} ]` for keys of several rows; values that are not UTF-8
  as `{"hex": ...}`), stored in MariaDB's `COMPRESS()` format (4-byte length + zlib), packed by the server.
- `hs_content_meta.history_from` is the oldest version history can rebuild. The first version written with history is
  the baseline: every other journal key is written at the version its row has (tombstones as deletes), and
  `history_from` is that version. A new set clears history. Retention (`Content:HistoryDays`, 0 keeps everything)
  moves `history_from` to the newest version applied before the cut and keeps each key's newest entry at or before it
  (and a retired key's last record). Retention runs only once a baseline exists (`history_from` set): a selective
  apply that is the first R6 version writes no baseline, and moving the floor over a history without one would make
  undo delete keys that had no entry. A `publish` (hs-control, which does not read `Content:HistoryDays`) never prunes;
  world's applies do.
- Undo and rollback run in one strict transaction from their first read: refused with unapplied edits (the first five
  named), below `history_from`, or for a domain without a way back ("no way back for domain N (name)"); the rows are
  written back (built-in tables generically; handler domains through `restore`), the tables read again, and the normal
  pipeline validates them strictly (a changed row is judged as an edit). Any refusal rolls the whole transaction back.
  Version kind 3 (undo) or 4 (rollback) with `rollback_to`. A zone (domain 5) goes back by its fed columns only
  (`short_name`, `long_name`, `expansion`, by `zone.id`): its other columns (safe points, levels, flags) are not
  journaled, so an edit of them since the target is not an unapplied edit and is kept; a row history lacks is deleted,
  one that is gone is inserted whole. Skill caps still go back whole (their unfed columns are `id` and the unused
  `class_`).
- Boot with no segments of the journal's version (a new build, a cleared folder) and an apply refused: the version is
  rebuilt from the tables, with the rows edited since taken from history. Adopt does the same for withheld rows
  instead of going stale. A full build takes the record of every retired item and spell from history (its newest live
  entry) and keeps it retired, so the wave 4 warning "N retired ids have no record to keep" no longer happens for ids
  retired after history starts. Ids retired before the first R6 version (the test server's three) stay unrecoverable:
  their rows are gone and history never saw them; only old-build segments had their records, and those do not load
  under a new build. The full-build writer now also keeps the retired flag of such records in the new bases (it was
  dropped before).
- Selective apply (owner answer 16): `#content apply only <domain>:<keys>|<domain>:* ... [note]` (domain by number or
  name), also `check only`; refused for the first apply of a set. Edited rows left out are "held": they keep their
  journal version and payload, taken from history (refused when history lacks them: "select them, or revert them");
  new rows and deletions left out are simply not journaled. A full registry build takes held items from history, never
  from the table. Quest drafts held use the handler's `keep` hook. A held row of a hashed domain (16-22) must have
  its history entry at exactly the journal's version (a gap, e.g. a version applied by a binary without history, is
  refused, never built from an older row). Domains of one group (6 and 24) share a table: a selection of one while the
  table holds an edit of the other is refused ("select 24:1 as well"), and any history row of either is checked
  against both domains' rows of the version. The registry's damage shields are only those the version holds live (a
  new shield row left out of a selection is not in its segments). Limitation: the client policy validation still
  judges the whole policy table, held edits included.
- `DomainHandler` gained `history` (rows as JSON by key), `payload` (a history row to the fed payload), `keep` (a held
  key's row for the handler's own plan) and `group` (a partner domain read with it: 6 and 24 share a table).
- hs-control's `publish` kind writes history like an apply (it runs `RunApply`). The audit hook is slice 3a's.

### Slice 7: running buffs keep their spell data

`Buffs_Struct::spell_version`, `RetiredSpells`, `BuffSpell`, the conversion of the 281 buff sites and the helpers
they call, the lint test, the sweep. The interim recalculation of slice 3c goes. If the owner takes the cheaper
option (section 17), this slice is dropped and the interim rule stays.

Unit tests: `RetiredSpellTest` (a buff at an older version reads the retired record; a new buff reads the current
one; two buffs of the same spell at different versions on one mob each read their own; the sweep frees unused
records), `BuffSpellLintTest`.

Live test, `buff_keep.quest`, with a self buff that adds HP (the script names it) and `buff_edit.sql` raising its HP
value by 40:

```
memorize SPELL 1
cast 1
expect-buff SPELL
mark-stat max_hp
say #content apply         # buff_edit.sql has run
wait 10
expect-stat-delta max_hp 0 # the running buff kept its data
click-off SPELL
mark-stat max_hp
cast 1
expect-buff SPELL
expect-stat-delta max_hp 40
```

**Built** (branch `phase2/s4-r7`; the owner chose A, step4-plan.md section 5): `common/retired_spells.{h,cpp}`
(`RetiredSpells`: `Find`, `Swap`, `Sweep`, the zone's table `Zone()`); `Buffs_Struct::spell_version` and `BuffSpell`
in `zone/common.h`; record overloads in `common/spdat.*` (`IsValidSpellRecord`, `IsEffectInSpell`,
`IsBeneficialSpell`, `IsDetrimentalSpell`, `IsGroupSpell`, `IsBlankSpellEffect`, `IsBardSong`, `IsDiscipline`,
`IsSuspendableSpell`, `IsRestAllowedSpell`, `GetSpellNimbusEffect`, the viral getters, `IsVirusSpell`,
`GetSpellProcLimitTimer`, the four counters, the two Aegolism checks, `IsInstrumentModifierAppliedToSpellEffect`,
`GetDamageShieldType`; the id forms call them); a record parameter on `Mob::ApplySpellsBonuses`,
`NegateSpellEffectBonuses`, `CalcSpellEffectValue`, `CalcSpellEffectValue_formula`, `CalcFocusEffect`,
`CheckStackConflict`, `CastOnCure`, `CastOnCurer`, `CastOnNumHitFade` (they judge the record they are given with
`IsValidSpellOrRecord`, not the id) and a `GetProcID` overload; the buff sites in
`zone/*.cpp` read through `BuffSpell` (240 calls: bonuses, ticks, fades and proc removal, focus from buffs, stacking,
cures, dispels, runes and num-hits, triggers, gravity, decay, root breaks, shield range, the buff-fade helpers, bot and
merc buff checks, the save and load paths); every buff gate reads `IsValidBuff` (`zone/common.h`: the buff's own
record is valid; 67 gates, among them `BuffProcess`, `DoBuffTic`, `CalcSpellBonuses`, `BuffFadeBySlot`, the save
paths), not `IsValidSpell(<buff>.spellid)`, which reads the current version: after a swap to another set or build
that lacks the id, a running buff still ticks, gives its bonuses and fades; `zone/zone_content_registry.cpp`'s interim rule (`FollowSpells`) replaced by `KeepBuffSpells` at the
swap and `SweepBuffSpells` once a minute. Tests: `RetiredSpellTest` (`tests/retired_spells_test.h`: the four cases
above, a new base, an unchanged spell, the record overloads against a zeroed record, an id the new version lacks) and `BuffSpellLintTest`
(`tests/buff_spell_lint_test.h`, reads `HS_SOURCE_DIR/zone`). Live test (written, not run yet):
`utils/content_registry/smoke/buff.sh` (`buff_setup.sql`/`.quest`, `buff_edit.sql`, `buff_keep.quest`,
`buff_retire.sql`/`.quest`, `buff_cleanup.quest`). Where it differs from the text above, briefly:

- `spell_version` is a zone-local generation, not a registry version: 1 at boot, +1 at each swap that took a registry
  version (versions restart with a new set and skip numbers). A buff that landed since the last swap holds 0 and
  reads the current record; at a swap every buff at 0 is pinned to the generation being left, before any domain hook
  runs, and the outgoing record of each changed spell a pinned buff reads at the current record is copied with the
  generations it was current in, `[since, stopped)`. So buffs loaded from the database (or zone state) also keep
  the data they had once a change comes, and nothing is recalculated at the swap. `AddBuff` and the load paths set 0.
- The lint catches `spells[<buff>.spellid]`, a record-overloaded helper called with `<buff>.spellid`, a gate
  `IsValidSpell(<buff>.spellid)`, and a call of one of the record-parameter functions above that passes
  `<buff>.spellid` without a record as its last argument (`BuffSpell(...)` or `&<record>`; the parameter defaults to
  null, so leaving it off would otherwise compile and read the current record). `<buff>`: a name holding `buf`, maybe
  behind `x->`, maybe indexed with one level of nesting (`buffs[spellbonuses.Root[...]]`). It cannot see a buff's id copied into a local first; those sites were converted
  by hand (`TryTriggerOnCastRequirement`, `HasSpellEffect`, the focus loops' trackers, the buff-fade helpers, the
  shield-target range in `attack.cpp`).
- Read with the current record still (the spell as a new action, or cosmetic): quest events, buff packets and names,
  `ResistSpell` and `GetActDoTDamage`/`GetActSpellHealing` inside a tick (the effect value itself is the buff's),
  `IsMesmerizeSpell`, `IsStackableDOT`, `IsCastOnFadeDurationSpell`, `IsPersistDeathSpell`, `GetSpellLevel` in
  stacking, `SpreadVirusEffect` and the recasts of `SetBuffDuration` (new casts), `TryTriggerOnCastProc`.
- A suspended pet's saved buffs are not seen by the sweep; brought back after their record went, they read the
  current data (as a saved buff does).
- Live: the test casts with `#castspell` (no spell book or class needed) a test spell of its own (44995, a copy of
  spell 278 with only +100 maximum hp); the stat is read after `#set haste 0` (recalculates bonuses), `#set hp 1` and
  `#heal` (the server sends its own maximum hp only when the current hp changes). The second check marks before the
  click-off, so the delta is the 40 the edit added. A retirement case is added: the running buff of a retired spell
  keeps +140 and gives back exactly that when clicked off.

### Slice 8: git export and import

`content:export`, `content:import` (whole folder and paths), auto-export after apply on the worker.

Unit tests: `ExportFormatTest` (escaping, NULL, multi-row blocks, file paths), `ImportTest` (a folder round trip
gives the same rows; a bad file changes nothing; paths touch only their keys), `GitArgvTest` (a note holding quotes,
`;` and `$(...)` reaches the commit message unchanged and runs nothing).

Live test: on the test server, export into an empty folder, import it back, `#content apply` reports "unchanged".
Apply a change with auto-export on and check the commit.

Built (slice R8): `common/content_export.{h,cpp}` (the tables and paths, the file format, `ExportWriter`,
`RunExport`, `RunImport` with `ImportScopeOf`, `ExportHistory` from `hs_content_history`, `SqlContentTables`,
`SqlHistorySource`), `common/content_git.{h,cpp}` (`CommitArgv`, `RunArgv`: `fork`/`execvp`, stdin over a socket pair
with `MSG_NOSIGNAL`, `GitCommit`), `world content:export` / `content:import` (`world/cli/cli_content_export.cpp`),
`Applier::SetAfter` / `AfterOf` and `ApplyInput::export_after` (`common/content_apply.*`), world's hook
(`world/world_content_feed.cpp`), rule `Content:AutoExport` (default true), hailstorm.json `content.export_dir`.
Unit tests: `ExportFormatTest`, `ExportPathTest`, `ImportTest`, `ImportPathsTest`, `HistoryExportTest`, `GitArgvTest`
in `tests/content_export_test.h` (tables and history in memory; git for real when the machine has it). Live test
(written, not run yet): `utils/content_registry/smoke/export.sh` with `export_unchanged.quest`, `export_apply.quest`,
`export_restore.quest` (reuses `items_edit.sql` / `items_restore.sql`). Where it differs from the text above, briefly:

- Import never applies, and `RunApply` kind import-apply stays refused ("content:import, then #content apply");
  `hs_content_versions.kind` 5 is unused. The import's audit row is `content.import`, source `cli-local`, target
  `content` / the folder, `after` with the counts per table and the keys (cut at 2000); it is written even when
  nothing moved.
- The auto-export runs on the Applier's thread after every apply, boot apply, undo, rollback and adopt that leaves a
  version served (not check or publish), after the result is posted. It works from the folder's `CONTENT_VERSION`:
  same set and older version, the newest history entry of each key changed since; another set, a newer version, no
  `CONTENT_VERSION` or one `content:export` wrote (`source tables`), the newest entry of every key at or below the version (files of keys without one are removed,
  for tables history has entries of). No history yet (`history_from` 0): skipped and logged. It writes only when the
  folder exists (world logs at boot when it does not; `content:export` makes it), commits only when the folder has a
  `.git` of its own, and never when the folder lies in the quests folder's repository.
- `git add -A -- . ':(exclude,glob)**/.*.tmp'` stages the whole folder (a repository of its own), not only what
  this run wrote: files an earlier `content:export` left untracked, and what a failed commit left, are committed by
  the next one. The commit is tried even when the folder already held the version (nothing staged: no commit). The
  commit
  message is `content v<N>: <note> (<who>)`, then one line per version when the export covers several (an adopt).
  Without a git identity the commit is made as `Hailstone Server <hailstone-server@localhost>`.
- Zones: files hold the whole row, but an import compares and writes back only `short_name`, `long_name` and
  `expansion` of a row that is there (as a rollback does); a missing row is inserted whole, rows of other `version`s
  are never touched. The client policy is one file per `(section, name)`; its history entries (domains 6 and 24) are
  the whole table, so an auto-export rewrites the `hs_client_policy` folder.
- Key parts that a file name cannot hold are `%XX` (a leading `.` too, `-` in the dashed names), an empty part is
  `%`. A file must hold the key its path names. CRLF line ends and a trimmed `column =` read as written.
- Import paths are relative to the folder (or absolute inside it); a named file that is gone removes its key, a named
  folder scopes every key under it, any other file under a table folder refuses the import. Names starting with `.`
  are ignored; the writer's temporary file is `.<name>.tmp`, so one a crash leaves is never content (nor committed).
- Every table's folder gets a `.gitkeep`, so an empty table keeps its folder. An import without paths leaves a table
  whose folder the export lacks entirely as it is (an export from a database without that table never empties it).
- `content:export` reads the tables in one snapshot, as `quests:export` does: unapplied edits are exported too.
  `CONTENT_VERSION` names `hs_content_meta`'s set and version with a line `source tables`, so the next auto-export
  rebuilds every key from history and no never-applied value stays in the files under a real version.
- `RunArgv` moves the pipe and socket descriptors above 2 before it forks (a world started with a standard
  descriptor closed can be given 0, 1 or 2; `dup2` onto itself would keep close-on-exec).

### New playprobe verbs

In the client repository's `tools/quest_probe.h`, only for testing (they change nothing in the client itself), for
the owner's approval. They are built in hailstone-native.md's slice N0 with every other step 4 verb, so one client
tools branch carries them all. Each waits up to 60 s, like the feed's verbs:

- `expect-item-name ITEMID TEXT`: every item with ITEMID in the possessions, bags and cursor is named TEXT.
- `expect-item-count ITEMID N`: the possessions, bags and cursor hold N items with ITEMID.
- `expect-item-stat ITEMID FIELD VALUE`: FIELD is one of `hp`, `mana`, `ac`, `price`, `delay`, `damage`.
- `mark-stat FIELD` and `expect-stat-delta FIELD N`: FIELD is `max_hp`, `max_mana` or `max_endurance`, as the client
  last heard them; the delta is against the last mark. Reason: concrete expectations that do not depend on the test
  character's base stats.
- `expect-aa-cost RANKID N`: the client's AA table holds RANKID with cost N.
- `expect-no-aa RANKID` (slice 5b): the table does not hold RANKID.

## 15. How it fits step 5

- Each zone thread keeps its own pin and swaps at its own tick boundary; `Now()` becomes `thread_local`, and with it
  `SPDAT_RECORDS`. **Built in H5-2** (zone-hosts.md H5-2): per-thread pins, a shared mapping cache, and a fallback to
  the newest swap for threads that never swapped. When a swap replaces that fallback, the old one is retired and gets
  the full retire keep, like a thread's swapped-out version.
- A zone's saved state carries `set_id`, `version` and `build_hash`, the retired spell records and each buff's
  `spell_version`. A host that loads a state at an older version maps that version if its files are still there, and
  otherwise loads the current one and runs the follow-ups as at a swap.
- Segments carry `record_size` and `build_hash` in the header and the build hash in the name, so a zone host on a
  new build with a different `ItemData` layout neither reads nor overwrites the old segments. A hot patch that
  changes those structs has the new build write its own segments for the current version first (an hs-control
  step: `world content:build-segments` from the new release, which builds from history like the boot rebuild).
- On several machines, hosts fetch segment files by `body_hash` from the file service planned for patching, and check
  the hash on the fetch thread.

## 16. Risks

| Risk | Mitigation |
|---|---|
| The SQL hash scan of `items` (about 120,000 rows × 300 columns) takes seconds and loads MariaDB at each apply | it runs on world's worker in a read-only snapshot; measure in slice 3b; database triggers recording dirty keys are the fallback |
| World boot grows by the base build (what `shared_memory` took) | from slice 3c, reuse the published segments when version and build hash match |
| World refuses to start when the tables hold invalid unapplied edits and no segments exist (before slice 6) | the message names the rows; keeping the shared memory folder across restarts avoids it; slice 6 removes the case |
| A delta that keeps growing is rewritten whole at every apply | compaction at `RegistryCompactPercent` |
| A Lua script keeps a `Lua_Item` or `Lua_Spell` for a long time and holds an old version mapped | small (a delta); `#content status` shows versions still pinned per zone |
| `Lua_Item` from an `ItemInstance` dangles when the instance is destroyed | already true today; refresh copies in place so the registry adds no new case |
| A mass change (all items) makes every zone walk every inventory and send many packets | byte comparison sends only what differs; packets are spread over ticks |
| Validation refuses changes admins expect to pass | `#content check` shows the reasons first; legacy rows only warn; the column-kind table is tested on stock rows |
| Retired records accumulate | few in practice; the management purge tool removes them |
| Slice 7 touches 281 buff sites and many helpers | mechanical, greppable, held by a lint test; it is last and can be dropped for the cheaper rule |
| History baseline size in the content DB | compressed; retention; the git export is the long-term copy |
| A rollback holds row locks on restored rows for seconds | rare; admin action; the lock covers only the restored keys |
| Launch scripts (docker entrypoint, Spire launcher) run `shared_memory` before world | it becomes a no-op that exits 0; update the scripts in slice 2 |
| Disabling an AA without the client change leaves it visible until relog | the server refuses training; slice 5b (approved, built) fixes it for clients with bit 2, also for one that was between zones at the swap (reset at zone-in) |
| Cross-zone difference for a few ticks after an apply, or longer for a zone whose `Prepare` fails | each zone swaps whole at its own boundary; zones retry and world resends; `#content status` lists zones behind |

## 17. Decisions that need the project owner

1. **AA table reset in the client** (slice 5b): capability bit 2 and `OP_HailstoneContent` kind 5. Without it,
   disabled or hidden AAs stay visible until relog.
2. **New playprobe verbs** in the client repository (test tool only).
3. **Deletes of applied items and spells are retirements**, not removals; really removing them waits for the
   management purge tool. Journaled AAs cannot be deleted, only disabled.
4. **Running buffs**: (A) keep their spell data, as the plan says (slice 7: `BuffSpell` at 281 sites plus helpers, a
   lint test), or (B) the cheaper rule: running buffs use the new data, with bonuses recalculated and stats resent at
   the swap (the interim rule, already built in slice 3c). B drops slice 7 entirely. Either way the Hailstone client
   shows the new spell text for an old buff.
5. **Selective apply** (`#content apply only <domain>:<keys>`) in slice 6, so one developer's apply does not publish
   another's half-finished edits. Import by paths is in slice 8 either way.
6. **World refuses to start** when the tables hold invalid unapplied edits and no segments of the applied version
   exist for this build (only before slice 6, or beyond the history window).
7. **No refunds** when an AA's cost changes.
8. **Running buffs keep their data only while they stay in the zone** (with A); a saved buff takes the current data
   when it loads. Step 5 keeps it across seamless moves.
9. **Item ids are capped at 1,048,575** (the link format).
10. **Open trades holding a changed item are cancelled.**
11. **`shared_memory` is retired** for items and spells; the test server's start scripts change with slice 2.
12. **History keeps a compressed copy of every journaled row** in the content DB (the cost of one-action undo).
13. **Item build rules** (`Items:Disable*`) take effect at the next world restart only.

## 18. Review response

| # | Finding | Outcome |
|---|---|---|
| 1 | boot builds segments from tables that may not match the journal | fixed: 7.4 boot rules; slices 2-3b always rebuild |
| 2 | legacy rule fails on the first apply | fixed: row classes in 6.1, baseline warns, `BaselineWarnTest` |
| 3 | rollback's nested transaction commits early | fixed: `WriteJournalBody`, one transaction in section 11, failing-validation case in `RollbackPlanTest` |
| 4 | `GetTransfer` on the worker races `Answer` | fixed: `RunApply` / `Feed::Adopt`, free `BuildTransfer`, `ApplySplitTest` |
| 5 | no consistent snapshot | fixed: 5.1 |
| 6 | slice 2 breaks the feed's spell reload | fixed: option (b), zone-private overlay until 3c |
| 7 | thread-local spell override is unrealistic | fixed: `BuffSpell` conversion with lint test, slice 7 sized; option B for the owner |
| 8 | delete-reference checks incomplete and racy | fixed: retirement (6.5) with the full holder and content lists; the worker needs the content DB only |
| 9 | AA resend floods clients | fixed: changed abilities only, through the per-client queue |
| 10 | cursor queue packets desync the client | fixed: front only (9.1), `CursorRefreshTest`, `cursor_live.quest` |
| 11 | round-trip check rejects legitimate rows; no wire check | fixed: `kItemColumnKinds`, `RoF2::ItemWireLimits`, stock fixture |
| 12 | slice 3 too large | fixed: 3a, 3b, 3c |
| 13 | failed zone swap left behind; zone-side hashing stalls | fixed: zone retries, world resends, status lists zones behind; world verifies, zones trust |
| 14 | one apply publishes others' edits; import overwrites | put to the owner (17.5); import by paths added |
| 15 | git on an unspecified thread, shell injection | fixed: worker, `fork`/`execvp`, message on stdin |
| 16 | live tests contradict rules, cannot fail | fixed: `#nukeitem`, `mark-stat`/`expect-stat-delta`, AA bonus check |
| 17 | build hash handling and file name collisions | fixed: build hash in names and `current`; rules read at boot; no version bump |
| 18 | smaller gaps | fixed: `RULE_CATEGORY(Content)`, `SPDAT_RECORDS` from `Now()`, stat updates, `db_str` warning, hash columns, `HashedRowTest` |
| 19 | inaccurate claims about the code | fixed: section 2 (patched file is seen by new zones; no pointer arithmetic, two `const_cast`s) |
