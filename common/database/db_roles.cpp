#include "common/database/db_roles.h"

#include <algorithm>

namespace hs::db {

namespace {

// docs/server/databases.md "Which tables". zone_flags (a character's zone access) stays Player: losing it loses
// progress. Data buckets are split by scope: data_buckets (character, account, bot) is Player and
// runtime_data_buckets (global, zone, NPC) is Runtime; add-on hs.state is per zone, so it is Runtime too.
const std::vector<std::string> kRuntime = {
	"dynamic_zone_lockouts",
	"dynamic_zone_members",
	"dynamic_zones",
	"hailstone_addon_state",
	"hs_admin_sessions",
	"hs_reload_generations",
	"hs_zone_hosts",
	"hs_zone_placement",
	"instance_list",
	"instance_list_player",
	"merchantlist_temp",
	"respawn_times",
	"runtime_data_buckets",
	"spawn2_disabled",
	"spawn_condition_values",
	"zone_state_spawns",
};

const std::vector<std::string> kLogs = {
	"bug_reports",
	"bugs",
	"hs_audit_log",
	"hs_event_summaries",
	"hs_process_events",
	"hs_zone_incidents",
	"petitions",
	"player_event_aa_purchase",
	"player_event_killed_named_npc",
	"player_event_killed_npc",
	"player_event_killed_raid_npc",
	"player_event_log_settings",
	"player_event_logs",
	"player_event_loot_items",
	"player_event_merchant_purchase",
	"player_event_merchant_sell",
	"player_event_npc_handin",
	"player_event_npc_handin_entries",
	"player_event_speech",
	"player_event_trade",
	"player_event_trade_entries",
	"reports",
};

const std::vector<std::string> kNone;

std::string g_runtime_schema;
std::string g_logs_schema;
const std::string kEmpty;

bool In(const std::vector<std::string>& list, std::string_view table)
{
	return std::binary_search(list.begin(), list.end(), table, [](const auto& a, const auto& b) {
		return std::string_view(a) < std::string_view(b);
	});
}

} // namespace

Role TableRole(std::string_view table)
{
	if (In(kRuntime, table)) return Role::Runtime;
	if (In(kLogs, table)) return Role::Logs;
	return Role::Player;
}

const char* RoleName(Role role)
{
	switch (role) {
	case Role::Player: return "player";
	case Role::Content: return "content";
	case Role::Runtime: return "runtime";
	case Role::Logs: return "logs";
	}
	return "player";
}

const std::vector<std::string>& RoleTables(Role role)
{
	if (role == Role::Runtime) return kRuntime;
	if (role == Role::Logs) return kLogs;
	return kNone;
}

void Configure(std::string runtime_schema, std::string logs_schema)
{
	g_runtime_schema = std::move(runtime_schema);
	g_logs_schema    = std::move(logs_schema);
}

const std::string& Schema(Role role)
{
	if (role == Role::Runtime) return g_runtime_schema;
	if (role == Role::Logs) return g_logs_schema;
	return kEmpty;
}

bool Split()
{
	return !g_runtime_schema.empty() || !g_logs_schema.empty();
}

namespace {

bool IdentChar(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
}

std::string Lower(std::string_view s)
{
	std::string out(s);
	for (auto& c : out) {
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
	}
	return out;
}

// A cheap test first: most queries name none of the moved tables (any case: SQL names are not case-sensitive here).
bool MayName(std::string_view sql)
{
	const std::string lower = Lower(sql);
	for (const auto* list : {&kRuntime, &kLogs}) {
		for (const auto& t : *list) {
			if (lower.find(t) != std::string::npos) return true;
		}
	}
	return false;
}

} // namespace

bool QualifyTables(std::string_view sql, std::string& out)
{
	if (!Split() || !MayName(sql)) return false;
	std::string result;
	result.reserve(sql.size() + 64);
	bool changed   = false;
	std::size_t i  = 0;
	const auto n   = sql.size();
	auto prev_sig  = [&]() -> char { // the last character written that is not a space
		for (auto it = result.rbegin(); it != result.rend(); ++it) {
			if (*it != ' ' && *it != '\t' && *it != '\n' && *it != '\r') return *it;
		}
		return 0;
	};
	while (i < n) {
		const char c = sql[i];
		// string literals: copied as they are
		if (c == '\'' || c == '"') {
			std::size_t j = i + 1;
			while (j < n && sql[j] != c) {
				if (sql[j] == '\\' && j + 1 < n) ++j;
				++j;
			}
			j = j < n ? j + 1 : n;
			result.append(sql.substr(i, j - i));
			i = j;
			continue;
		}
		// comments
		if (c == '#' || (c == '-' && i + 1 < n && sql[i + 1] == '-')) {
			std::size_t j = sql.find('\n', i);
			j = j == std::string_view::npos ? n : j;
			result.append(sql.substr(i, j - i));
			i = j;
			continue;
		}
		if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
			std::size_t j = sql.find("*/", i + 2);
			j = j == std::string_view::npos ? n : j + 2;
			result.append(sql.substr(i, j - i));
			i = j;
			continue;
		}
		// identifiers: `name` or a bare word
		std::size_t start = i, end = i;
		std::string_view name;
		if (c == '`') {
			std::size_t j = sql.find('`', i + 1);
			if (j == std::string_view::npos) {
				result.append(sql.substr(i));
				break;
			}
			name = sql.substr(i + 1, j - i - 1);
			end  = j + 1;
		} else if (IdentChar(c) && !(c >= '0' && c <= '9')) {
			std::size_t j = i;
			while (j < n && IdentChar(sql[j])) ++j;
			name = sql.substr(i, j - i);
			end  = j;
		} else {
			result.push_back(c);
			++i;
			continue;
		}
		// part of a dotted name (schema.table, table.column): left alone
		std::size_t k = end;
		while (k < n && (sql[k] == ' ' || sql[k] == '\t' || sql[k] == '\n' || sql[k] == '\r')) ++k;
		const bool dotted = (k < n && sql[k] == '.') || prev_sig() == '.';
		// an alias: after a subquery's ")" or after AS
		bool alias = prev_sig() == ')';
		if (!alias && result.size() >= 2) {
			std::size_t e = result.size();
			while (e > 0 && (result[e - 1] == ' ' || result[e - 1] == '\t' || result[e - 1] == '\n' || result[e - 1] == '\r')) --e;
			std::size_t b = e;
			while (b > 0 && IdentChar(result[b - 1])) --b;
			alias = Lower(std::string_view(result).substr(b, e - b)) == "as";
		}
		if (!dotted && !alias) {
			const std::string table = Lower(name);
			const Role role         = TableRole(table);
			if ((role == Role::Runtime || role == Role::Logs) && !Schema(role).empty()) {
				result += "`" + Schema(role) + "`.`" + table + "`";
				changed = true;
				i       = end;
				continue;
			}
		}
		result.append(sql.substr(start, end - start));
		i = end;
	}
	if (!changed) return false;
	out = std::move(result);
	return true;
}

std::string Table(std::string_view table)
{
	const std::string& schema = Schema(TableRole(table));
	if (schema.empty()) return std::string(table);
	return "`" + schema + "`.`" + std::string(table) + "`";
}

} // namespace hs::db
