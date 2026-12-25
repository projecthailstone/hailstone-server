/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "common/database/engine_ddl.h"

#include "common/database/db_roles.h"
#include "common/dbcore.h"
#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/quest_data_domain.h"

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace hs::db {

namespace {

std::atomic<uint8_t> g_mode{static_cast<uint8_t>(DdlMode::Create)};

EngineDdl Ddl(const char* name, DdlTarget target, std::string sql, DdlFollowUp follow_up = {})
{
	return EngineDdl{name, target, std::move(sql), std::move(follow_up)};
}

// The registry (hot-patch-ops.md 5.4). Every statement here is listed by name in utils/scripts/engine_ddl_allow.txt;
// engine_ddl_lint.py checks both ways and runs each through the migration linter's expand rules. The statements are
// the step 4 engine tables as they were, moved here unchanged (the owners' comments stay with their call sites).
// Do not add an entry for a new table or column: that is a custom migration with phase expand.
std::vector<EngineDdl> MakeList()
{
	using T = DdlTarget;
	std::vector<EngineDdl> v;

	// common/eqemu_logsys.cpp (stock): world, UCS, login and the tools make them when missing; zone never does
	v.push_back(Ddl("discord_webhooks", T::Player,
		"CREATE TABLE IF NOT EXISTS discord_webhooks ("
		"id INT auto_increment primary key NULL, "
		"webhook_name varchar(100) NULL, "
		"webhook_url varchar(255) NULL, "
		"created_at DATETIME NULL, "
		"deleted_at DATETIME NULL"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci"));
	v.push_back(Ddl("logsys_categories", T::Player,
		"CREATE TABLE IF NOT EXISTS `logsys_categories` ("
		"`log_category_id` int(11) NOT NULL, "
		"`log_category_description` varchar(150) DEFAULT NULL, "
		"`log_to_console` smallint(11) DEFAULT 0, "
		"`log_to_file` smallint(11) DEFAULT 0, "
		"`log_to_gmsay` smallint(11) DEFAULT 0, "
		"`log_to_discord` smallint(11) DEFAULT 0, "
		"`discord_webhook_id` int(11) DEFAULT 0, "
		"PRIMARY KEY (`log_category_id`)"
		") ENGINE=InnoDB DEFAULT CHARSET=latin1"));

	// common/data_bucket.cpp: DataBucket::PrepareTables (world)
	v.push_back(Ddl("runtime_data_buckets", T::Player,
		"CREATE TABLE IF NOT EXISTS runtime_data_buckets ("
		"`id` bigint(11) unsigned NOT NULL AUTO_INCREMENT, "
		"`key` varchar(100) DEFAULT NULL, "
		"`value` text DEFAULT NULL, "
		"`expires` int(11) unsigned DEFAULT 0, "
		"`account_id` bigint(11) unsigned DEFAULT 0, "
		"`character_id` bigint(11) unsigned NOT NULL DEFAULT 0, "
		"`npc_id` int(11) unsigned NOT NULL DEFAULT 0, "
		"`bot_id` int(11) unsigned NOT NULL DEFAULT 0, "
		"`zone_id` smallint(11) unsigned NOT NULL DEFAULT 0, "
		"`instance_id` smallint(11) unsigned NOT NULL DEFAULT 0, "
		"PRIMARY KEY (`id`), "
		"UNIQUE KEY `keys` (`key`,`character_id`,`npc_id`,`bot_id`,`account_id`,`zone_id`,`instance_id`), "
		"KEY `idx_npc_expires` (`npc_id`,`expires`), "
		"KEY `idx_bot_expires` (`bot_id`,`expires`), "
		"KEY `idx_zone_instance_expires` (`zone_id`,`instance_id`,`expires`)"
		") ENGINE=InnoDB AUTO_INCREMENT=1000000000000 DEFAULT CHARSET=utf8mb4"));

	// common/content_feed.cpp: Feed::EnsureTables (world, hs-control)
	v.push_back(Ddl("hs_content_meta", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_content_meta ("
		"id TINYINT UNSIGNED NOT NULL, "
		"set_id BIGINT UNSIGNED NOT NULL, "
		"version INT UNSIGNED NOT NULL, "
		"applied_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP, "
		"PRIMARY KEY (id)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_content_feed", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_content_feed ("
		"domain TINYINT UNSIGNED NOT NULL, "
		"row_key VARCHAR(64) NOT NULL, "
		"version INT UNSIGNED NOT NULL, "
		"hash BIGINT UNSIGNED NOT NULL, "
		"deleted TINYINT UNSIGNED NOT NULL DEFAULT 0, "
		"resend TINYINT UNSIGNED NOT NULL DEFAULT 0, "
		"PRIMARY KEY (domain, row_key), "
		"KEY version (version)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_content_meta.registry", T::Content,
		"ALTER TABLE hs_content_meta "
		"ADD COLUMN IF NOT EXISTS applied_by VARCHAR(64) NOT NULL DEFAULT '', "
		"ADD COLUMN IF NOT EXISTS registry_version INT UNSIGNED NOT NULL DEFAULT 0, "
		"ADD COLUMN IF NOT EXISTS build_hash BIGINT UNSIGNED NOT NULL DEFAULT 0"));
	v.push_back(Ddl("hs_content_versions", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_content_versions ("
		"version INT UNSIGNED NOT NULL, "
		"set_id BIGINT UNSIGNED NOT NULL, "
		"applied_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP, "
		"applied_by VARCHAR(64) NOT NULL, "
		"kind TINYINT UNSIGNED NOT NULL, "
		"rollback_to INT UNSIGNED NULL, "
		"note VARCHAR(255) NOT NULL DEFAULT '', "
		"added INT UNSIGNED NOT NULL, "
		"changed INT UNSIGNED NOT NULL, "
		"removed INT UNSIGNED NOT NULL, "
		"domains INT UNSIGNED NOT NULL, "
		"warnings INT UNSIGNED NOT NULL DEFAULT 0, "
		"PRIMARY KEY (version)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_content_history", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_content_history ("
		"domain TINYINT UNSIGNED NOT NULL, "
		"row_key VARCHAR(64) NOT NULL, "
		"version INT UNSIGNED NOT NULL, "
		"op TINYINT UNSIGNED NOT NULL, "
		"row_data MEDIUMBLOB NULL, "
		"PRIMARY KEY (domain, row_key, version), "
		"KEY version (version)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_content_meta.history_from", T::Content,
		"ALTER TABLE hs_content_meta ADD COLUMN IF NOT EXISTS history_from INT UNSIGNED NOT NULL DEFAULT 0"));

	// common/database/script_store.cpp: ScriptStore::EnsureTable (world, zone, hs-control)
	v.push_back(Ddl("quest_scripts", T::Content,
		"CREATE TABLE IF NOT EXISTS quest_scripts ("
		"path VARCHAR(255) NOT NULL, "
		"body MEDIUMBLOB NOT NULL, "
		"checksum CHAR(32) NOT NULL, "
		"updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP, "
		"updated_by VARCHAR(64) NOT NULL DEFAULT '', "
		"attach VARCHAR(255) NULL, "
		"attach_sum CHAR(32) NULL, "
		"handlers TINYINT UNSIGNED NULL, "
		"data_name VARCHAR(64) NULL, "
		"PRIMARY KEY (path), KEY data_name (data_name)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("quest_scripts.columns", T::Content,
		"ALTER TABLE quest_scripts ADD COLUMN IF NOT EXISTS attach VARCHAR(255) NULL, "
		"ADD COLUMN IF NOT EXISTS attach_sum CHAR(32) NULL, "
		"ADD COLUMN IF NOT EXISTS handlers TINYINT UNSIGNED NULL, "
		"ADD COLUMN IF NOT EXISTS data_name VARCHAR(64) NULL, "
		"ADD KEY IF NOT EXISTS data_name (data_name)",
		// data_name (quest-data.md 10, slice Q6) added to a table an older build made: rescan every script once
		DdlFollowUp{"data_name", "UPDATE quest_scripts SET handlers = NULL, updated_at = updated_at"}));

	// common/hs_audit.cpp: hs::audit::EnsureTable (world, hs-control); a logs table (db_roles.cpp kLogs)
	v.push_back(Ddl("hs_audit_log", T::Content, fmt::format(
		"CREATE TABLE IF NOT EXISTS `{}` ("
		"`id` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, "
		"`at` DATETIME(6) NOT NULL, "
		"`source` ENUM('web','cli','cli-local','ingame','world','system') NOT NULL, "
		"`admin_id` INT UNSIGNED NULL, "
		"`admin_name` VARCHAR(64) NOT NULL DEFAULT '', "
		"`role` VARCHAR(32) NOT NULL DEFAULT '', "
		"`request_id` CHAR(16) NOT NULL DEFAULT '', "
		"`action` VARCHAR(64) NOT NULL, "
		"`result` ENUM('ok','denied','failed','requested','unknown') NOT NULL, "
		"`target_type` VARCHAR(64) NOT NULL DEFAULT '', "
		"`target_key` VARCHAR(512) NOT NULL DEFAULT '', "
		"`changeset_id` BIGINT UNSIGNED NULL, "
		"`content_version` INT UNSIGNED NULL, "
		"`before` LONGTEXT NULL, "
		"`after` LONGTEXT NULL, "
		"`message` TEXT NOT NULL, "
		"`seal_seq` BIGINT UNSIGNED NULL, "
		"`hash` BINARY(32) NULL, "
		"PRIMARY KEY (`id`), "
		"UNIQUE KEY `seal_seq` (`seal_seq`), "
		"KEY `at` (`at`), "
		"KEY `admin_name` (`admin_name`), "
		"KEY `action` (`action`)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin",
		hs::audit::kTable)));

	// common/quest_data_store.cpp: hs::quests::data::EnsureTables (world, hs-control); hs_quest first (foreign keys)
	v.push_back(Ddl("hs_quest", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_quest ("
		"id INT UNSIGNED NOT NULL AUTO_INCREMENT, "
		"name VARCHAR(64) NOT NULL, "
		"title VARCHAR(128) NOT NULL DEFAULT '', "
		"return_items ENUM('rule','always') NOT NULL DEFAULT 'rule', "
		"enabled TINYINT NOT NULL DEFAULT 1, "
		"notes TEXT NOT NULL DEFAULT '', "
		"updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP, "
		"updated_by VARCHAR(64) NOT NULL DEFAULT '', "
		"PRIMARY KEY (id), UNIQUE KEY name (name)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_quest_rule", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_quest_rule ("
		"id INT UNSIGNED NOT NULL AUTO_INCREMENT, "
		"quest_id INT UNSIGNED NOT NULL, "
		"`event` ENUM('say','trade') NOT NULL, "
		"seq SMALLINT UNSIGNED NOT NULL, "
		"`stop` TINYINT NOT NULL DEFAULT 1, "
		"cond_when ENUM('before','after') NOT NULL DEFAULT 'before', "
		"platinum INT UNSIGNED NOT NULL DEFAULT 0, "
		"gold INT UNSIGNED NOT NULL DEFAULT 0, "
		"silver INT UNSIGNED NOT NULL DEFAULT 0, "
		"copper INT UNSIGNED NOT NULL DEFAULT 0, "
		"note VARCHAR(255) NOT NULL DEFAULT '', "
		"PRIMARY KEY (id), UNIQUE KEY quest_event_seq (quest_id, `event`, seq), "
		"CONSTRAINT hs_quest_rule_quest FOREIGN KEY (quest_id) REFERENCES hs_quest (id) ON DELETE CASCADE"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_quest_keyword", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_quest_keyword ("
		"rule_id INT UNSIGNED NOT NULL, "
		"seq TINYINT UNSIGNED NOT NULL, "
		"`match` ENUM('contains','pattern','regex') NOT NULL DEFAULT 'contains', "
		"`text` VARCHAR(255) NOT NULL, "
		"PRIMARY KEY (rule_id, seq), "
		"CONSTRAINT hs_quest_keyword_rule FOREIGN KEY (rule_id) REFERENCES hs_quest_rule (id) ON DELETE CASCADE"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_quest_handin", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_quest_handin ("
		"rule_id INT UNSIGNED NOT NULL, "
		"item_id INT UNSIGNED NOT NULL, "
		"`count` SMALLINT UNSIGNED NOT NULL, "
		"PRIMARY KEY (rule_id, item_id), KEY item_id (item_id), "
		"CONSTRAINT hs_quest_handin_rule FOREIGN KEY (rule_id) REFERENCES hs_quest_rule (id) ON DELETE CASCADE"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_quest_cond", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_quest_cond ("
		"rule_id INT UNSIGNED NOT NULL, "
		"seq TINYINT UNSIGNED NOT NULL, "
		"kind VARCHAR(24) NOT NULL, "
		"args TEXT NOT NULL CHECK (JSON_VALID(args)), "
		"PRIMARY KEY (rule_id, seq), "
		"CONSTRAINT hs_quest_cond_rule FOREIGN KEY (rule_id) REFERENCES hs_quest_rule (id) ON DELETE CASCADE"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_quest_action", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_quest_action ("
		"rule_id INT UNSIGNED NOT NULL, "
		"seq SMALLINT UNSIGNED NOT NULL, "
		"kind VARCHAR(24) NOT NULL, "
		"args TEXT NOT NULL CHECK (JSON_VALID(args)), "
		"PRIMARY KEY (rule_id, seq), "
		"CONSTRAINT hs_quest_action_rule FOREIGN KEY (rule_id) REFERENCES hs_quest_rule (id) ON DELETE CASCADE"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));

	// common/quest_data_domain.cpp: hs::quests::data::EnsurePublishedTable (world, hs-control)
	v.push_back(Ddl("hs_quest_published", T::Content, fmt::format(
		"CREATE TABLE IF NOT EXISTS {} ("
		"name VARCHAR(64) NOT NULL, "
		"version INT UNSIGNED NOT NULL, "
		"json_hash BIGINT UNSIGNED NOT NULL, "
		"hash BIGINT UNSIGNED NOT NULL, "
		"deleted TINYINT NOT NULL DEFAULT 0, "
		"has_say TINYINT NOT NULL DEFAULT 0, "
		"has_trade TINYINT NOT NULL DEFAULT 0, "
		"hooks VARCHAR({}) NOT NULL DEFAULT '', "
		"body MEDIUMTEXT NOT NULL, "
		"PRIMARY KEY (name), KEY version (version)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin",
		hs::quests::data::kPublishedTable, hs::quests::data::kMaxHooksText)));

	// common/content_changes.cpp: hs::content::changes::EnsureTables (hs-control)
	v.push_back(Ddl("hs_change_sets", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_change_sets ("
		"id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, "
		"title VARCHAR(200) NOT NULL DEFAULT '', "
		"description TEXT NULL, "
		"state ENUM('draft','submitted','approved','rejected','published','abandoned','failed') NOT NULL DEFAULT 'draft', "
		"created_by VARCHAR(64) NOT NULL DEFAULT '', "
		"created_by_id INT UNSIGNED NOT NULL DEFAULT 0, "
		"created_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP, "
		"updated_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP, "
		"submitted_at DATETIME NULL, "
		"reviewed_by VARCHAR(64) NULL, "
		"reviewed_by_id INT UNSIGNED NULL, "
		"reviewed_at DATETIME NULL, "
		"review_note TEXT NULL, "
		"published_by VARCHAR(64) NULL, "
		"published_at DATETIME NULL, "
		"content_version INT UNSIGNED NULL, "
		"live_state ENUM('none','pending','live') NOT NULL DEFAULT 'none', "
		"live_at DATETIME NULL, "
		"effects LONGTEXT NULL, "
		"reverts_id BIGINT UNSIGNED NULL, "
		"git_commit CHAR(40) NULL, "
		"validation LONGTEXT NULL, "
		"approved_direct_edits CHAR(64) NULL, "
		"PRIMARY KEY (id), KEY live_state (live_state), KEY state (state)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
	v.push_back(Ddl("hs_change_set_rows", T::Content,
		"CREATE TABLE IF NOT EXISTS hs_change_set_rows ("
		"changeset_id BIGINT UNSIGNED NOT NULL, "
		"table_name VARCHAR(64) NOT NULL, "
		"row_key VARCHAR(512) NOT NULL, "
		"op ENUM('insert','update','delete') NOT NULL, "
		"base_hash BINARY(32) NULL, "
		"base_row LONGBLOB NULL, "
		"new_row LONGBLOB NULL, "
		"seq INT NOT NULL DEFAULT 0, "
		"PRIMARY KEY (changeset_id, table_name, row_key)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));

	// hs-control/auth/store.cpp: SqlAuthStore::EnsureTables (hs-control); hs_admin_sessions is a runtime table
	v.push_back(Ddl("hs_admin_accounts", T::Player,
		"CREATE TABLE IF NOT EXISTS `hs_admin_accounts` ("
		"`id` INT UNSIGNED NOT NULL AUTO_INCREMENT, "
		"`name` VARCHAR(64) NOT NULL COLLATE utf8mb4_unicode_ci, "
		"`password_hash` VARCHAR(128) NOT NULL, "
		"`role` ENUM('owner','admin','gm','content_developer','read_only') NOT NULL, "
		"`totp_secret` VARBINARY(64) NULL, "
		"`totp_pending` VARBINARY(64) NULL, "
		"`totp_last_step` BIGINT NOT NULL DEFAULT 0, "
		"`recovery_codes` TEXT NULL, "
		"`game_account_id` INT UNSIGNED NULL, "
		"`disabled` TINYINT NOT NULL DEFAULT 0, "
		"`must_change_password` TINYINT NOT NULL DEFAULT 0, "
		"`failed_logins` INT NOT NULL DEFAULT 0, "
		"`locked_until` DATETIME NULL, "
		"`grants` SET('quests.edit') NOT NULL DEFAULT '', "
		"`created_at` DATETIME NOT NULL, "
		"`created_by` VARCHAR(64) NOT NULL DEFAULT '', "
		"`password_changed_at` DATETIME NULL, "
		"`last_login_at` DATETIME NULL, "
		"PRIMARY KEY (`id`), UNIQUE KEY `name` (`name`)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));
	v.push_back(Ddl("hs_admin_tokens", T::Player,
		"CREATE TABLE IF NOT EXISTS `hs_admin_tokens` ("
		"`id` INT UNSIGNED NOT NULL AUTO_INCREMENT, "
		"`admin_id` INT UNSIGNED NOT NULL, "
		"`name` VARCHAR(64) NOT NULL, "
		"`token_hash` BINARY(32) NOT NULL, "
		"`role` ENUM('owner','admin','gm','content_developer','read_only') NOT NULL, "
		"`created_at` DATETIME NOT NULL, "
		"`last_used_at` DATETIME NULL, "
		"`expires_at` DATETIME NOT NULL, "
		"`revoked_at` DATETIME NULL, "
		"PRIMARY KEY (`id`), UNIQUE KEY `token_hash` (`token_hash`), KEY `admin_id` (`admin_id`)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));
	v.push_back(Ddl("hs_admin_sessions", T::Player,
		"CREATE TABLE IF NOT EXISTS `hs_admin_sessions` ("
		"`token_hash` BINARY(32) NOT NULL, "
		"`admin_id` INT UNSIGNED NOT NULL, "
		"`kind` ENUM('web','cli') NOT NULL, "
		"`created_at` DATETIME NOT NULL, "
		"`last_seen_at` DATETIME NOT NULL, "
		"`expires_at` DATETIME NOT NULL, "
		"`user_agent` VARCHAR(255) NOT NULL DEFAULT '', "
		"PRIMARY KEY (`token_hash`), KEY `admin_id` (`admin_id`)"
		") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));

	// zone/addon_host.cpp: AddonHost::EnsureTables (zone, at the first add-on load); hailstone_addon_state is runtime
	v.push_back(Ddl("hailstone_addon_migrations", T::Player,
		"CREATE TABLE IF NOT EXISTS hailstone_addon_migrations ("
		"addon VARCHAR(32) NOT NULL, migration VARCHAR(128) NOT NULL, applied_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
		" PRIMARY KEY (addon, migration)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));
	v.push_back(Ddl("hailstone_addon_settings", T::Player,
		"CREATE TABLE IF NOT EXISTS hailstone_addon_settings ("
		"addon VARCHAR(32) NOT NULL, name VARCHAR(32) NOT NULL, value TEXT NOT NULL,"
		" PRIMARY KEY (addon, name)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));
	v.push_back(Ddl("hailstone_addon_policy", T::Player,
		"CREATE TABLE IF NOT EXISTS hailstone_addon_policy ("
		"addon VARCHAR(32) NOT NULL PRIMARY KEY, enabled TINYINT NOT NULL DEFAULT 1,"
		" caps VARCHAR(255) NOT NULL DEFAULT '' COMMENT 'granted capabilities, comma separated; empty: what the manifest asks',"
		" notes VARCHAR(255) NOT NULL DEFAULT '') ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));
	v.push_back(Ddl("hailstone_addon_state", T::Player,
		"CREATE TABLE IF NOT EXISTS hailstone_addon_state ("
		"addon VARCHAR(32) NOT NULL, zone VARCHAR(32) NOT NULL, version SMALLINT NOT NULL DEFAULT 0,"
		" state MEDIUMTEXT NOT NULL COMMENT 'hs.state, serialized (zone/addon_sandbox.h), hex',"
		" saved_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
		" PRIMARY KEY (addon, zone, version)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4"));
	return v;
}

// ---- reading a statement ----

struct Word {
	std::string text;   // as written, backticks removed
	bool        quoted = false;
	char        punct  = 0; // a punctuation character, else 0
};

std::string Lower(std::string_view s)
{
	std::string out(s);
	for (auto& c : out) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return out;
}

bool IsKw(const Word& w, std::string_view kw)
{
	return !w.quoted && !w.punct && Lower(w.text) == kw;
}

std::vector<Word> Words(std::string_view sql)
{
	std::vector<Word> out;
	size_t i = 0;
	while (i < sql.size()) {
		const char c = sql[i];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			++i;
			continue;
		}
		if (c == '`') {
			const size_t j = sql.find('`', i + 1);
			const size_t e = j == std::string_view::npos ? sql.size() : j;
			out.push_back(Word{std::string(sql.substr(i + 1, e - i - 1)), true, 0});
			i = e + 1;
			continue;
		}
		if (c == '\'' || c == '"') {
			size_t j = i + 1;
			while (j < sql.size() && sql[j] != c) {
				j += sql[j] == '\\' ? 2 : 1;
			}
			out.push_back(Word{std::string(sql.substr(i + 1, std::min(j, sql.size()) - i - 1)), true, 0});
			i = j + 1;
			continue;
		}
		const bool ident = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
		if (ident) {
			size_t j = i;
			while (j < sql.size()) {
				const char d = sql[j];
				if (!((d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z') || (d >= '0' && d <= '9') || d == '_' || d == '$')) {
					break;
				}
				++j;
			}
			out.push_back(Word{std::string(sql.substr(i, j - i)), false, 0});
			i = j;
			continue;
		}
		out.push_back(Word{std::string(1, c), false, c});
		++i;
	}
	return out;
}

// The parts of [from, to) split on top-level commas.
std::vector<std::vector<Word>> SplitTop(const std::vector<Word>& w, size_t from, size_t to)
{
	std::vector<std::vector<Word>> parts(1);
	int depth = 0;
	for (size_t k = from; k < to; ++k) {
		if (w[k].punct == '(') {
			++depth;
		}
		else if (w[k].punct == ')') {
			--depth;
		}
		if (depth == 0 && w[k].punct == ',') {
			parts.emplace_back();
			continue;
		}
		parts.back().push_back(w[k]);
	}
	return parts;
}

// A possibly dotted name at w[k]: its last part, lower case; k moves past it.
std::string Name(const std::vector<Word>& w, size_t& k)
{
	std::string name;
	if (k < w.size() && !w[k].punct) {
		name = w[k++].text;
	}
	while (k + 1 < w.size() && w[k].punct == '.' && !w[k + 1].punct) {
		name = w[k + 1].text;
		k += 2;
	}
	return Lower(name);
}

bool SkipWords(const std::vector<Word>& w, size_t& k, std::initializer_list<std::string_view> kws)
{
	size_t j = k;
	for (auto kw : kws) {
		if (j >= w.size() || !IsKw(w[j], kw)) {
			return false;
		}
		++j;
	}
	k = j;
	return true;
}

bool IsKeyWord(const Word& w)
{
	for (auto kw : {"key", "index", "primary", "unique", "fulltext", "spatial", "constraint", "foreign", "check", "period"}) {
		if (IsKw(w, kw)) {
			return true;
		}
	}
	return false;
}

std::mutex&            CheckedMutex() { static std::mutex m; return m; }
std::set<std::string>& Checked() { static std::set<std::string> s; return s; }

bool RunOnDb(void* ctx, const std::string& sql, std::string* error)
{
	auto r = static_cast<DBcore*>(ctx)->QueryDatabase(sql);
	if (!r.Success()) {
		if (error) {
			*error = r.ErrorMessage();
		}
		return false;
	}
	return true;
}

} // namespace

void SetDdlMode(DdlMode mode)
{
	g_mode.store(static_cast<uint8_t>(mode));
}

DdlMode GetDdlMode()
{
	return static_cast<DdlMode>(g_mode.load());
}

const char* DdlModeName(DdlMode mode)
{
	return mode == DdlMode::Check ? "check" : "create";
}

DdlMode DdlModeFor(bool migrate_at_boot)
{
	return migrate_at_boot ? DdlMode::Create : DdlMode::Check;
}

const char* DdlTargetName(DdlTarget target)
{
	return target == DdlTarget::Content ? "content" : "player";
}

const std::vector<EngineDdl>& EngineDdlList()
{
	static const std::vector<EngineDdl> list = MakeList();
	return list;
}

const EngineDdl* FindEngineDdl(std::string_view name)
{
	for (const auto& e : EngineDdlList()) {
		if (e.name == name) {
			return &e;
		}
	}
	return nullptr;
}

const std::string& EngineDdlSql(std::string_view name)
{
	static const std::string none;
	const auto* e = FindEngineDdl(name);
	return e ? e->sql : none;
}

bool ParseDdl(std::string_view sql, DdlShape* out, std::string* error)
{
	*out = DdlShape{};
	const auto w = Words(sql);
	size_t     k = 0;
	auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	if (SkipWords(w, k, {"create", "table"})) {
		SkipWords(w, k, {"if", "not", "exists"});
		out->create = true;
		out->table  = Name(w, k);
		if (out->table.empty() || k >= w.size() || w[k].punct != '(') {
			return fail("no table name or column list after CREATE TABLE");
		}
		int    depth = 0;
		size_t end   = k;
		for (; end < w.size(); ++end) {
			if (w[end].punct == '(') {
				++depth;
			}
			else if (w[end].punct == ')' && --depth == 0) {
				break;
			}
		}
		if (end >= w.size()) {
			return fail("the column list after CREATE TABLE is not closed");
		}
		for (const auto& part : SplitTop(w, k + 1, end)) {
			if (part.empty() || IsKeyWord(part[0])) {
				continue;
			}
			out->columns.push_back(Lower(part[0].text));
		}
		if (out->columns.empty()) {
			return fail("no column after CREATE TABLE");
		}
		return true;
	}
	if (SkipWords(w, k, {"alter", "table"})) {
		out->table = Name(w, k);
		if (out->table.empty()) {
			return fail("no table name after ALTER TABLE");
		}
		for (const auto& part : SplitTop(w, k, w.size())) {
			size_t j = 0;
			if (!SkipWords(part, j, {"add"})) {
				return fail("EnsureDdl only checks ALTER TABLE ... ADD COLUMN and ADD KEY/INDEX");
			}
			if (j < part.size() && (IsKw(part[j], "key") || IsKw(part[j], "index"))) {
				++j;
				SkipWords(part, j, {"if", "not", "exists"});
				if (j >= part.size() || part[j].punct) {
					return fail("ADD KEY without a name");
				}
				out->indexes.push_back(Lower(part[j].text));
				continue;
			}
			SkipWords(part, j, {"column"});
			SkipWords(part, j, {"if", "not", "exists"});
			if (j >= part.size() || part[j].punct || IsKeyWord(part[j])) {
				return fail("EnsureDdl only checks ALTER TABLE ... ADD COLUMN and ADD KEY/INDEX");
			}
			out->columns.push_back(Lower(part[j].text));
		}
		return true;
	}
	return fail("EnsureDdl only takes CREATE TABLE and ALTER TABLE ... ADD");
}

std::vector<std::string> MissingFor(const DdlShape& shape, const TableState& state)
{
	std::vector<std::string> out;
	if (!state.exists) {
		out.push_back(fmt::format("table {}", shape.table));
		return out;
	}
	for (const auto& c : shape.columns) {
		if (!state.columns.count(c)) {
			out.push_back(fmt::format("column {}.{}", shape.table, c));
		}
	}
	for (const auto& i : shape.indexes) {
		if (!state.indexes.count(i)) {
			out.push_back(fmt::format("index {}.{}", shape.table, i));
		}
	}
	return out;
}

bool DbSchemaReader::Read(const std::string& table, TableState* out, std::string* error)
{
	*out = TableState{};
	const auto& schema = Schema(TableRole(table));
	const auto  where  = fmt::format(
		"TABLE_SCHEMA = {} AND TABLE_NAME = '{}'",
		schema.empty() ? std::string("DATABASE()") : "'" + m_db.Escape(schema) + "'", m_db.Escape(table)
	);
	auto c = m_db.QueryDatabase("SELECT LOWER(COLUMN_NAME) FROM information_schema.COLUMNS WHERE " + where);
	if (!c.Success()) {
		if (error) {
			*error = c.ErrorMessage();
		}
		return false;
	}
	for (auto row : c) {
		if (row[0]) {
			out->columns.insert(row[0]);
		}
	}
	out->exists = !out->columns.empty();
	if (!out->exists) {
		return true;
	}
	auto i = m_db.QueryDatabase("SELECT DISTINCT LOWER(INDEX_NAME) FROM information_schema.STATISTICS WHERE " + where);
	if (!i.Success()) {
		if (error) {
			*error = i.ErrorMessage();
		}
		return false;
	}
	for (auto row : i) {
		if (row[0]) {
			out->indexes.insert(row[0]);
		}
	}
	return true;
}

bool IsPrivilegeDenied(std::string_view error)
{
	// ER_TABLEACCESS_DENIED_ERROR 1142 "CREATE command denied to user ...", ER_COLUMNACCESS_DENIED_ERROR 1143,
	// ER_DBACCESS_DENIED_ERROR 1044 "Access denied for user ... to database ..."
	return error.find("command denied to user") != std::string_view::npos ||
	       error.find("Access denied for user") != std::string_view::npos;
}

bool EnsureDdlWith(DdlMode mode, std::string_view name, const std::string& statement, SchemaReader& reader,
	DdlRunner run, void* ctx, std::string* error, const DdlFollowUp& follow_up)
{
	auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	if (mode == DdlMode::Create) {
		std::string why;
		bool        follow = false;
		if (!follow_up.column.empty()) {
			DdlShape   shape;
			TableState state;
			if (!ParseDdl(statement, &shape, &why) || !reader.Read(shape.table, &state, &why)) {
				return fail(fmt::format("[{}] cannot be read before it runs: {}", name, why));
			}
			follow = state.exists && !state.columns.count(follow_up.column);
		}
		if (!run(ctx, statement, &why)) {
			if (!IsPrivilegeDenied(why)) {
				return fail(fmt::format("[{}] failed: {}", name, why));
			}
			// hot-patch-ops.md 12.6 (slice D5-9): a user that may not run the statement (hs_audit_log once the game
			// user has only INSERT and SELECT on it) checks that what it makes is there, as check mode does
			const std::string denied = why;
			std::string       missing;
			if (!EnsureDdlWith(DdlMode::Check, name, statement, reader, run, ctx, &missing)) {
				return fail(fmt::format("[{}] refused ({}) and not made by an administrator: {}", name, denied, missing));
			}
			return true;
		}
		if (follow) {
			if (!run(ctx, follow_up.sql, &why)) {
				return fail(fmt::format("[{}] added {} but its follow-up failed: {}", name, follow_up.column, why));
			}
			LogInfo("Engine table [{}]: [{}] added, follow-up ran ({})", name, follow_up.column, follow_up.sql);
		}
		return true;
	}
	DdlShape    shape;
	std::string why;
	if (!ParseDdl(statement, &shape, &why)) {
		return fail(fmt::format("[{}] cannot be checked: {}", name, why));
	}
	TableState state;
	if (!reader.Read(shape.table, &state, &why)) {
		return fail(fmt::format("[{}] cannot be checked: {}", name, why));
	}
	const auto missing = MissingFor(shape, state);
	if (!missing.empty()) {
		std::string list;
		for (const auto& m : missing) {
			list += (list.empty() ? "" : ", ") + m;
		}
		return fail(fmt::format(
			"[{}] is not in the database ({} missing) and this process makes no schema change "
			"(database.migrate_at_boot is false): run [world database:updates --phase expand]", name, list
		));
	}
	return true;
}

namespace {

bool EnsureDdlFollowing(DBcore& db, std::string_view name, const std::string& statement, const DdlFollowUp& follow_up,
	std::string* error)
{
	const auto mode = GetDdlMode();
	if (mode == DdlMode::Check) {
		std::lock_guard<std::mutex> lock(CheckedMutex());
		if (Checked().count(std::string(name))) {
			return true;
		}
	}
	DbSchemaReader reader(db);
	std::string    why;
	if (!EnsureDdlWith(mode, name, statement, reader, &RunOnDb, &db, &why, follow_up)) {
		if (mode == DdlMode::Check) {
			LogError("Engine table {}", why);
		}
		if (error) {
			*error = why;
		}
		return false;
	}
	if (mode == DdlMode::Check) {
		std::lock_guard<std::mutex> lock(CheckedMutex());
		Checked().insert(std::string(name));
	}
	return true;
}

} // namespace

bool EnsureDdl(DBcore& db, std::string_view name, const std::string& statement, std::string* error)
{
	return EnsureDdlFollowing(db, name, statement, DdlFollowUp{}, error);
}

bool EnsureEngineDdl(DBcore& db, std::string_view name, std::string* error)
{
	const auto* e = FindEngineDdl(name);
	if (!e) {
		if (error) {
			*error = fmt::format("[{}] is not in the engine DDL registry", name);
		}
		LogError("Engine table [{}] is not in the engine DDL registry (common/database/engine_ddl.cpp)", name);
		return false;
	}
	return EnsureDdlFollowing(db, e->name, e->sql, e->follow_up, error);
}

bool RunEngineDdl(DBcore& player, DBcore& content, DdlMode mode, std::vector<std::string>* problems)
{
	bool ok = true;
	for (const auto& e : EngineDdlList()) {
		DBcore&        db = e.target == DdlTarget::Content ? content : player;
		DbSchemaReader reader(db);
		std::string    why;
		if (!EnsureDdlWith(mode, e.name, e.sql, reader, &RunOnDb, &db, &why, e.follow_up)) {
			ok = false;
			if (problems) {
				problems->push_back(why);
			}
		}
	}
	return ok;
}

} // namespace hs::db
