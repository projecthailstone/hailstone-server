// Fixture for migration_lint.py (hot-patch-ops.md 5.1, 5.3, slice D5-3b): one entry per rule. The comment above each
// names what the linter must find; test_hs_migration_lint.py holds the same list.
std::vector<ManifestEntry> manifest_entries_custom = {
	// 1 none: a new table with its seed rows, a nullable column at the end of a player table (online), an index (online)
	ManifestEntry{
		.version = 1,
		.description = "clean_expand",
		.sql = R"(
CREATE TABLE IF NOT EXISTS `things` (
  `id` int NOT NULL,
  `a` int NOT NULL DEFAULT 0,
  `legacy` int NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB;
INSERT IGNORE INTO `things` (`id`) VALUES (1), (2);
ALTER TABLE `account` ADD COLUMN IF NOT EXISTS `note` varchar(64) NULL, ALGORITHM=INSTANT;
ALTER TABLE `account` ADD COLUMN `flags` int unsigned NOT NULL DEFAULT 0 COMMENT 'a; b', ALGORITHM=INPLACE, LOCK=NONE;
CREATE INDEX `by_note` ON `account` (`note`) ALGORITHM=INPLACE LOCK=NONE;
-- a comment with a ; in it
)",
		.content_schema_update = false,
		.phase = MigrationPhase::Expand,
	},
	// 2 phase-missing
	ManifestEntry{
		.version = 2,
		.description = "no_phase",
		.sql = "CREATE TABLE IF NOT EXISTS `p` (`id` int NOT NULL)",
	},
	// 3 after-first
	ManifestEntry{
		.version = 3,
		.description = "after",
		.sql = "ALTER TABLE `account` ADD COLUMN `b` int NULL AFTER `note`, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Expand,
	},
	// 4 replaced-table: widgets is REPLACEd by WidgetRepository
	ManifestEntry{
		.version = 4,
		.description = "replaced",
		.sql = "ALTER TABLE `widgets` ADD COLUMN `colour` int NULL, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Expand,
	},
	// 5 online-alter: a player table without an online algorithm
	ManifestEntry{
		.version = 5,
		.description = "copying_alter",
		.sql = "ALTER TABLE `account` ADD COLUMN `c` int NULL",
		.phase = MigrationPhase::Expand,
	},
	// 6 none: the content database is rebuilt from the export, so it needs no online algorithm
	ManifestEntry{
		.version = 6,
		.description = "content_alter",
		.sql = "ALTER TABLE `items` ADD COLUMN `hs_flag` int NULL",
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// 7 online-alter: INPLACE without LOCK=NONE, on a runtime table
	ManifestEntry{
		.version = 7,
		.description = "inplace_locked",
		.sql = "ALTER TABLE `respawn_times` ADD INDEX `by_x` (`x`), ALGORITHM=INPLACE",
		.phase = MigrationPhase::Expand,
	},
	// 8 phase-statement: DROP COLUMN is contract
	ManifestEntry{
		.version = 8,
		.description = "drop_in_expand",
		.sql = "ALTER TABLE `account` DROP COLUMN `c`, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Expand,
	},
	// 9 phase-statement: NOT NULL without a default is contract
	ManifestEntry{
		.version = 9,
		.description = "not_null",
		.sql = "ALTER TABLE `account` ADD COLUMN `d` int NOT NULL, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Expand,
	},
	// 10 phase-statement: an UPDATE of existing rows is data
	ManifestEntry{
		.version = 10,
		.description = "update_in_expand",
		.sql = "UPDATE `account` SET `note` = ''",
		.phase = MigrationPhase::Expand,
	},
	// 11 after-release: a contract entry without after_release
	ManifestEntry{
		.version = 11,
		.description = "contract_no_release",
		.sql = "DROP TABLE IF EXISTS `old_things`",
		.phase = MigrationPhase::Contract,
	},
	// 12 none: a contract entry with its release
	ManifestEntry{
		.version = 12,
		.description = "contract_ok",
		.sql = "ALTER TABLE `things` DROP COLUMN `legacy`, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Contract,
		.after_release = "0123456789ab",
	},
	// 13 after-release: only contract entries name one
	ManifestEntry{
		.version = 13,
		.description = "expand_with_release",
		.sql = "CREATE TABLE IF NOT EXISTS `q` (`id` int NOT NULL)",
		.phase = MigrationPhase::Expand,
		.after_release = "0123456789ab",
	},
	// 14 data-comment: no rule-1 marker
	ManifestEntry{
		.version = 14,
		.description = "data_no_comment",
		.sql = "UPDATE `things` SET `a` = 1 WHERE `a` = 0",
		.phase = MigrationPhase::Data,
	},
	// 15 batch-where: rule-1: writes-both. The WHERE never stops matching the converted rows
	ManifestEntry{
		.version = 15,
		.description = "batch_endless",
		.sql = "UPDATE `things` SET `a` = `id` * 2 WHERE `id` > 0 LIMIT {batch_rows}",
		.phase = MigrationPhase::Data,
	},
	// 16 none
	ManifestEntry{
		.version = 16,
		.description = "batch_ok",
		.sql = R"(
-- rule-1: derived (the new build reads a and treats b as a cache)
UPDATE `things` SET `b` = `a` * 2 WHERE `b` IS NULL LIMIT {batch_rows};
)",
		.phase = MigrationPhase::Data,
	},
	// 17 batch-where: rule-1: writes-both. An INSERT ... SELECT without an anti-join keeps picking the same rows
	ManifestEntry{
		.version = 17,
		.description = "batch_insert",
		.sql = "INSERT IGNORE INTO `things_side` (`id`) SELECT `id` FROM `things` WHERE `a` > 0 LIMIT {batch_rows}",
		.phase = MigrationPhase::Data,
	},
	// 18 batch-where: rule-1: writes-both. {batch_rows} that is not the LIMIT
	ManifestEntry{
		.version = 18,
		.description = "batch_no_limit",
		.sql = "UPDATE `things` SET `b` = {batch_rows} WHERE `b` IS NULL",
		.phase = MigrationPhase::Data,
	},
	// 19 contract-touched: old_things is dropped by contract entry 11
	ManifestEntry{
		.version = 19,
		.description = "touch_dropped_table",
		.sql = "ALTER TABLE `old_things` ADD COLUMN `x` int NULL, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Expand,
	},
	// 20 contract-touched: things.legacy is dropped by contract entry 12
	ManifestEntry{
		.version = 20,
		.description = "touch_dropped_column",
		.sql = "ALTER TABLE `things` ADD COLUMN `legacy` int NULL, ALGORITHM=INSTANT",
		.phase = MigrationPhase::Expand,
	},
	// 21 none: the SQL is a constant (world/fx_sql.cpp)
	ManifestEntry{
		.version = 21,
		.description = "from_constant",
		.sql = fx::seed::kCreateSql,
		.phase = MigrationPhase::Expand,
	},
	// 22 sql-source: a constant the linter cannot find
	ManifestEntry{
		.version = 22,
		.description = "unknown_constant",
		.sql = fx::seed::kMissingSql,
		.phase = MigrationPhase::Expand,
	},
	// 23 none: an offline entry may do anything
	ManifestEntry{
		.version = 23,
		.description = "offline",
		.sql = "ALTER TABLE `account` ENGINE=InnoDB; DROP TABLE `zzz`; ALTER TABLE `widgets` ADD COLUMN `w` int NOT NULL FIRST",
		.phase = MigrationPhase::Offline,
	},
	// 24 phase-statement: ENGINE= copies the table
	ManifestEntry{
		.version = 24,
		.description = "engine",
		.sql = "ALTER TABLE `account` ENGINE=InnoDB, ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 25 phase-statement: a UNIQUE key can refuse the old build's writes
	ManifestEntry{
		.version = 25,
		.description = "unique",
		.sql = "ALTER TABLE `account` ADD UNIQUE KEY `u` (`note`), ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 26 none: the entry's own new table needs no online algorithm and may take anything
	ManifestEntry{
		.version = 26,
		.description = "own_table",
		.sql = "CREATE TABLE IF NOT EXISTS `fresh` (`id` int NOT NULL); ALTER TABLE `fresh` ADD COLUMN `x` int NOT NULL AFTER `id`; UPDATE `fresh` SET `x` = 1",
		.phase = MigrationPhase::Expand,
	},
	// 27 phase-statement: an upsert changes existing rows
	ManifestEntry{
		.version = 27,
		.description = "upsert",
		.sql = "INSERT INTO `account` (`id`, `note`) VALUES (1, 'x') ON DUPLICATE KEY UPDATE `note` = 'x'",
		.phase = MigrationPhase::Expand,
	},
	// 28 none: rule-1: writes-both. Batched DELETE, and a batched INSERT ... SELECT with NOT EXISTS
	ManifestEntry{
		.version = 28,
		.description = "batch_delete_and_insert",
		.sql = "DELETE FROM `things_old` LIMIT {batch_rows}; INSERT INTO `things_side` (`id`) SELECT t.`id` FROM `things` t WHERE NOT EXISTS (SELECT 1 FROM `things_side` s WHERE s.`id` = t.`id`) LIMIT {batch_rows}",
		.phase = MigrationPhase::Data,
	},
	// 29 phase-statement: MODIFY with no old definition cannot be proven a widening (a content table: no online rule)
	ManifestEntry{
		.version = 29,
		.description = "modify_unknown",
		.sql = "ALTER TABLE `npc_types` MODIFY COLUMN `name` varchar(10) NOT NULL",
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// 30 phase-statement: NULL to NOT NULL, though INPLACE, LOCK=NONE takes it (the old build's INSERTs leave it NULL)
	// widens: character_data.title varchar(32) NULL
	ManifestEntry{
		.version = 30,
		.description = "modify_not_null",
		.sql = "ALTER TABLE `character_data` MODIFY `title` varchar(32) NOT NULL, ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 31 phase-statement: a same-name CHANGE that narrows a content column
	// widens: items.price int NOT NULL DEFAULT 0
	ManifestEntry{
		.version = 31,
		.description = "change_narrow",
		.sql = "ALTER TABLE `items` CHANGE `price` `price` tinyint NOT NULL DEFAULT 0",
		.content_schema_update = true,
		.phase = MigrationPhase::Expand,
	},
	// 32 none: a widening the comment proves: INT to BIGINT, VARCHAR(32) to VARCHAR(64), still NULL
	// widens: character_data.gold int unsigned NOT NULL DEFAULT 0
	// widens: character_data.suffix varchar(32) NULL
	ManifestEntry{
		.version = 32,
		.description = "modify_widen",
		.sql = "ALTER TABLE `character_data` MODIFY `gold` bigint unsigned NOT NULL DEFAULT 0, MODIFY COLUMN `suffix` varchar(64) NULL, ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 33 none: a table the next entries change, its columns known from here
	ManifestEntry{
		.version = 33,
		.description = "hist_create",
		.sql = "CREATE TABLE IF NOT EXISTS `hist` (`id` int NOT NULL, `n` int NOT NULL DEFAULT 0, `v` varchar(16) NULL, `kind` enum('a','b') NOT NULL DEFAULT 'a', PRIMARY KEY (`id`))",
		.phase = MigrationPhase::Expand,
	},
	// 34 phase-statement: INT to SMALLINT narrows (the old definition is entry 33's)
	ManifestEntry{
		.version = 34,
		.description = "hist_narrow",
		.sql = "ALTER TABLE `hist` MODIFY `n` smallint NOT NULL DEFAULT 0, ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 35 none: VARCHAR(16) to VARCHAR(32) and an ENUM value added at the end, both proven from entry 33
	ManifestEntry{
		.version = 35,
		.description = "hist_widen",
		.sql = "ALTER TABLE `hist` MODIFY `v` varchar(32) NULL, MODIFY `kind` enum('a','b','c') NOT NULL DEFAULT 'a', ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 36 phase-statement: an ENUM value removed, and a DEFAULT lost (entry 35's definitions)
	ManifestEntry{
		.version = 36,
		.description = "hist_enum_shrink",
		.sql = "ALTER TABLE `hist` MODIFY `kind` enum('a','c') NOT NULL DEFAULT 'a', MODIFY `v` varchar(32) NOT NULL, ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Expand,
	},
	// 37 none: narrowing is a contract change (after its release)
	ManifestEntry{
		.version = 37,
		.description = "hist_contract",
		.sql = "ALTER TABLE `hist` MODIFY `n` tinyint NOT NULL DEFAULT 0, ALGORITHM=INPLACE, LOCK=NONE",
		.phase = MigrationPhase::Contract,
		.after_release = "abcdef1",
	},
};

// Used for testing
//	ManifestEntry{
//		.version = 9229,
//		.sql = "DROP TABLE everything",
//	}
