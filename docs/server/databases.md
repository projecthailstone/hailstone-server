# The four databases

Hailstone Server groups its data by how the data behaves. The rule: **anything that holds items or money stays in the player
database**, even if it changes all the time. That keeps trades, loot, bazaar sales and parcels all or nothing.

| Role | What's in it | If it's lost |
|---|---|---|
| Player | accounts, characters, inventory, money, corpses, bazaar and buyer, parcels, world containers, lockouts, zone flags, character, account and bot data buckets (`data_buckets`), hs-control's admin accounts and API tokens (`hs_admin_accounts`, `hs_admin_tokens`), private petition triage history (`hs_support_actions`, custom expand 40), crash decisions (`hs_crash_actions`, custom expand 41), historical crash metadata (`hs_crash_archive`, custom expand 43), currency requests and delivery receipts (`hs_currency_adjustments`, custom expand 42), the step 5 counters (`hs_counters`: group and raid ids, world and holder epochs; [world-ha.md](world-ha.md)), the step 5 holders and character online leases (`hs_holders`, `hs_character_online`; [world-ha.md](world-ha.md) 5), dropped items on the ground (`hs_ground_items`; [zone-state.md](zone-state.md) 10.2), the zone effects a takeover applies (`hs_zone_effects`; [zone-state.md](zone-state.md) 10.1), zone ownership, its epoch and lease (`hs_zone_owner`; [zone-state.md](zone-state.md) 9.2), the applied custom migrations (`hs_migrations_applied`, made by the migration runner; [hot-patch-ops.md](hot-patch-ops.md) 5.2), the deploy records (`hs_releases`, `hs_deploys`, `hs_deploy_steps`; [hot-patch-ops.md](hot-patch-ops.md) 7.2.1), the backup runs (`hs_backup_runs`; [hot-patch-ops.md](hot-patch-ops.md) 12.3.1), every table not listed below | unacceptable |
| Content | NPCs, items, spells, loot, spawns, zones, doors, ground spawns, client strings (`db_str`) (EQEmu's `content_db`), quests (`quest_scripts`, the quest data drafts `hs_quest` and its five child tables, `hs_quest_published`), the Hailstone tables (`hs_client_policy`, `hs_fellowship_kit_categories`, `hs_fellowship_kits`), hs-control's change sets (`hs_change_sets`, `hs_change_set_rows`), and the content journal (`hs_content_meta`, `hs_content_feed`, `hs_content_versions`, `hs_content_history`; [content-feed.md](content-feed.md)), and the publish hold during a deploy (`hs_content_holds`; [hot-patch-ops.md](hot-patch-ops.md) 4.5) | rebuilt from the git export; a lost journal is made again at the next world boot with a new set id, and clients fetch the content again |
| Runtime | `respawn_times`, `spawn_condition_values`, `spawn2_disabled`, `merchantlist_temp`, `zone_state_spawns`, `instance_list`, `instance_list_player`, `dynamic_zones`, `dynamic_zone_members`, `dynamic_zone_lockouts`, global, zone and NPC data buckets (`runtime_data_buckets`), add-on `hs.state` (`hailstone_addon_state`), hs-control's sessions (`hs_admin_sessions`), the zone hosts and placement (`hs_zone_hosts`, `hs_zone_placement`, written by hs-control; [zone-hosts.md](zone-hosts.md) 6.4), the reload history (`hs_reload_generations`, written by world; [hot-patch-ops.md](hot-patch-ops.md) 9.3) | spawns reset, merchants restock, instances close |
| Logs | the `player_event_*` tables, `petitions`, `bugs`, `bug_reports`, `reports`, the audit log (`hs_audit_log`, sealed by hs-control; [management.md](management.md)), the per-day player event summaries (`hs_event_summaries`, kept for good; [hot-patch-ops.md](hot-patch-ops.md) 12.10), every start and exit of an hs-node process (`hs_process_events`, written by hs-control; [zone-hosts.md](zone-hosts.md) 6.4), zone crash history (`hs_zone_incidents`, [zone-state.md](zone-state.md) 11.3) | history and recorded crash counts lost |

The Runtime and Logs lists live in `common/database/db_roles.cpp`. Content uses the [separate inventory](#moving-content-out-of-player). Two tables are placed differently from the plan:

- `zone_flags` stays Player, because it holds a character's zone access and losing it loses progress.
- Data buckets are split by scope, below.

## Content domains

Every table the content journal (`hs_content_meta`, `hs_content_feed`) versions belongs to one numbered domain. The
table is in code (`common/content_feed.h`, `hs::content::kDomain*`); [step4-plan.md](step4-plan.md) is the list of
record. Domains 1-15 are fed to Hailstone clients ([content-feed.md](content-feed.md)); 16-31 are the server's own:
journaled and versioned like the others, never put in a transfer body (`hs::content::ServerOnly`). A domain other than
1-5 takes part in an apply through a `DomainHandler` (`common/content_domains.h`), and a zone reacts to it with
`hs::content::zone::OnDomainChanged`.

| Number | Domain | Source (content DB) | Fed | Owner |
|---|---|---|---|---|
| 1 | strings | `db_str` | yes | content-feed.md |
| 2 | spells | `spells_new` | yes | content-feed.md |
| 3 | base data | `base_data` | yes | content-feed.md |
| 4 | skill caps | `skill_caps` | yes | content-feed.md |
| 5 | zones | `zone` (version 0) | yes | content-feed.md |
| 6 | policy | `hs_client_policy`, client form | yes | hailstone-native.md |
| 7 | kit categories | `hs_fellowship_kit_categories` | yes | hailstone-native.md |
| 8-15 | free for fed domains | | | |
| 16 | items | `items` | no | content-registry.md |
| 17 | spell server data | `damageshieldtypes` | no | content-registry.md |
| 18 | AA abilities | `aa_ability` | no | content-registry.md |
| 19 | AA ranks | `aa_ranks` | no | content-registry.md |
| 20 | AA rank effects | `aa_rank_effects` | no | content-registry.md |
| 21 | AA rank prerequisites | `aa_rank_prereqs` | no | content-registry.md |
| 22 | quests | quest data drafts (canonical JSON) | no | quest-data.md |
| 23 | kits | `hs_fellowship_kits` | no | hailstone-native.md |
| 24 | server policy | `hs_client_policy`, server keys | no | hailstone-native.md |
| 25-31 | free for server-only domains | | | |

Every domain in the table is built (phase two step 4). Domains 1-5 are read by the feed itself; 16-21 by the content
registry (`common/content_validate.*`, `common/content_aa.*`; [content-registry.md](content-registry.md)); the others
through their handlers: 6 and 24 (`hs_client_policy`, custom migration 15) in
`common/hailstone/client_policy_store.cpp`, 7 and 23 (`hs_fellowship_kit_categories`, `hs_fellowship_kits`, custom
migration 14) in `common/fellowship_kit_domains.cpp`, and 22 (quest data) in `common/quest_data_domain.cpp`, which also
writes `hs_quest_published` (made by world and hs-control at start when missing), what zones run, in the journal's
transaction.

## Data buckets

A bucket's scope decides its table. The scope is the one `DataBucket::SetData` gives a key: character first, then account, NPC, bot and zone, and global when none is set.

- **Player:** character, account and bot buckets go in `data_buckets`. They are a player's progress.
- **Runtime:** global, zone and NPC buckets go in `runtime_data_buckets`. They are world state.

`DataBucket` routes each read and write by the key's scope (`DataBucket::PlayerScoped`). Maintenance that does not know a scope, such as purging expired buckets, deleting an instance's buckets, or `#databuckets`, covers both tables. `runtime_data_buckets` numbers its rows from 10^12, so a row's id never names a row in the other table; the bucket cache relies on that.

At boot, world creates `runtime_data_buckets` and moves any global, zone or NPC rows still in `data_buckets` into it.

Add-on `hs.state` is saved per zone and instance version, so `hailstone_addon_state` is Runtime too. An add-on that needs per-character data uses character-scoped buckets, which stay Player.

## Today: four schemas on one server

The runtime and logs tables move into their own schemas (for example `peq_runtime` and `peq_logs`) on the same
MariaDB server. Content can share Player or use its own schema and connection. A transaction can span schemas
on the **same connection**. A commit on the Player connection does not commit a separate Content transaction.

A query doesn't need to know where a table lives. When the server is split, every query passes through
`hs::db::QualifyTables` in `DBcore` and in prepared statements. It rewrites each bare name of a runtime or logs table
to `` `schema`.`table` ``. It leaves alone:

- names inside string literals and comments;
- names that are already dotted;
- `table.column` references, which MariaDB resolves by the table's own name;
- aliases (after `AS`, or after a subquery's closing parenthesis).

This covers repositories, raw SQL and quest SQL alike. `tests/db_roles_test.h` covers the rewriter.

Later, the runtime and logs schemas can move to their own MariaDB instances for their own tuning (for example
`innodb_flush_log_at_trx_commit=2` for runtime). Before that, queries that join across roles have to be split up.
`world database:split` on a test server shows which ones exist.

## Splitting Runtime and Logs

1. **Grant access.** The game's database user needs rights on the new schemas. A database administrator runs:

   ```sql
   CREATE DATABASE peq_runtime; CREATE DATABASE peq_logs;
   GRANT ALL PRIVILEGES ON peq_runtime.* TO '<game-user>'@'<game-host>';
   GRANT ALL PRIVILEGES ON peq_logs.* TO '<game-user>'@'<game-host>';
   ```

   Step 5 (slice D5-9, [hot-patch-ops.md](hot-patch-ops.md) 12.6 and 12.9) narrows the logs grant once the tables
   are moved: `world database:grants` prints the SQL (from `kLogs` in `db_roles.cpp`): `CREATE` on the logs schema,
   every privilege on each logs table but `hs_audit_log`, only `SELECT` and `INSERT` of the unsealed columns on
   `hs_audit_log` (never `seal_seq` or `hash`), and the
   sealer user `hs_sealer` with `UPDATE (seal_seq, hash)`. `utils/db/d5_9_grants.sh` applies it as root and runs
   `world database:grants --check`; run it again after a release adds a logs table (world logs an error at boot
   naming a logs table the game user cannot use). After `world database:split --undo`, remove `hs-control/sealer.json`.

2. **Name the schemas.** Put this in `hailstorm.json`, next to `eqemu_config.json`:

   ```json
   { "database": { "runtime_schema": "peq_runtime", "logs_schema": "peq_logs" } }
   ```

   `hailstorm.json` holds Hailstone Server's own settings. Spire rewrites `eqemu_config.json` and drops keys it doesn't know,
   so they can't go there. If `server.database.runtime_schema` / `logs_schema` are set in `eqemu_config.json`,
   `hailstorm.json` wins.

3. **Move the tables.** Run `world database:split` with the server stopped, then start the server.
   - It moves each table with `RENAME TABLE`, which is instant and keeps the data.
   - It skips tables already moved.
   - If a table exists in both places and the destination copy is empty, it drops that copy and moves the table. A new build's zones create their tables in the new place before the split has run. If both copies have rows, it refuses.
   - At boot, world reports any runtime or logs table still left in the player schema.

**To undo:** `world database:split --undo` moves the tables back. Then remove the schemas from `hailstorm.json` and
restart.

**Backups.** Back up each schema on its own schedule. A player-schema dump no longer contains the runtime and logs
tables.

## Moving Content out of Player

Use this procedure for MariaDB 11.8 with all roles on one server. The Runtime and Logs split above leaves
Content in Player. Check both the active configuration and `information_schema.tables` before planning a move.
Count `BASE TABLE` separately from `VIEW`. An empty Content host in `eqemu_config.json` selects Player.

[content_split.py](../../utils/db/content_split.py) emits SQL for the installed subset of
`DatabaseSchema::GetContentTables()`, static mercenary definitions, the extra tables in `ReaderTables()` and
the two find and alert tables in the custom Content migration. The inventory excludes mutable mercenaries,
character flags, currency, inventory, object contents, runtime buckets and audit records. Review any custom
tables independently. The tool reads this checkout's C++ lists, so use the source matching the release.

1. Rehearse on an isolated restore. Check for active players, stop game and management writers and pause backup
   jobs. Save the configuration, grants and a verified dump of all schemas. Keep the original manifest and both
   SQL files privately with that dump. For example, with a local administrator client and the example schema names,

   ```sh
   umask 077
   mariadb -NB -e "SELECT table_name FROM information_schema.tables WHERE table_schema='peq' AND table_type='BASE TABLE' ORDER BY table_name" > player.tables
   python3 utils/db/content_split.py apply peq peq_content player.tables > apply.sql
   python3 utils/db/content_split.py undo peq peq_content player.tables > undo.sql
   ```

2. Check the generated table list, foreign keys and triggers. Create an empty `peq_content` using Player's
   character set and collation. Record checksums for every base table. Run `mariadb < apply.sql` without
   `--force`. A single multi-table rename moves the InnoDB tables. Separate DDL statements create updatable
   `ALGORITHM=MERGE SQL SECURITY INVOKER` views under the old names. These support legacy joins and Spire
   without duplicating data. The whole script is **not** one transaction. Keep writers stopped if it fails.
3. Give the existing game and migration principals the corresponding privileges on Content. Give the backup
   principal the same dump permissions as on Player. Reissue the optional reader's table-specific SELECT grants
   on Content. Verify a read of Content succeeds and reads of the **qualified** Player account and character
   tables are refused. Leave Logs audit permissions unchanged.
4. In the private `eqemu_config.json`, copy `server.database` connection fields to `server.content_database`
   with the same host, port and game credentials and set its `db` to `peq_content`. The host must be present.
   Set `CONTENT_SCHEMA=peq_content` in the backup configuration and install the updated backup scripts.
   Compare all base-table checksums by original table name. Confirm one updatable invoker view per moved table
   and that the quest foreign keys still reference Content.
5. Start the backup service and server. Run `world database:engine-ddl`, verify both zone hosts and the dashboard,
   and test login, inventory, zoning and camp. Take and restore a new dump immediately. Load `content.sql.zst`
   before `player.sql.zst` so the views resolve. When testing a named dump, specify a UTC
   `--to` after the last file completed. The default target is ten minutes ago. Use each dump file's own GTID for replay. Keep recovery points
   on each side of the rename. Avoid replaying the cross-schema DDL from a pre-split dump.

Run Content DDL on the direct Content connection. MariaDB freezes the column list of a view at creation.
Refresh the corresponding Player view after changing a table's columns and include a view for new tables used
by mixed queries. Never run a table replacement or truncate against a compatibility view.

**Rollback** requires stopped writers. If the rename did not happen, leave Player in place. Otherwise check for
new tables or modified views and review the saved inverse SQL. Run `mariadb < undo.sql` to remove the compatibility
views and move the current tables back. Restore the saved configuration and grants, verify the base tables and
restart. Take another backup. Do not replace newer player progress with the pre-cutover dump.
