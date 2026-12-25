#pragma once

#include "common/database.h"
#include "common/database/db_roles.h"

#include <set>
#include <string>
#include <vector>

namespace hs::events {

// Call inside the writer's strict transaction, before any inserts. Open every
// target first so its metadata stays pinned through commit or rollback.
inline bool EtlStorageReady(Database& db, const std::vector<std::string>& tables)
{
	if (tables.empty()) return false;
	const std::set<std::string> targets(tables.begin(), tables.end());
	std::string joins, names;
	for (const auto& name : targets) {
		if (!name.starts_with("player_event_") || name.size() > 64 ||
		    name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos ||
		    hs::db::TableRole(name) != hs::db::Role::Logs) return false;
		if (!joins.empty()) {
			joins += " CROSS JOIN ";
			names += ",";
		}
		joins += "`" + name + "`";
		names += "BINARY '" + name + "'";
	}
	if (!db.QueryDatabase("SELECT 1 FROM " + joins + " WHERE 0", false).Success()) return false;

	// DBcore qualifies the join above. Resolve the same physical schema for
	// metadata, where names are string literals. Repositories insert zero IDs
	// and rely on the server to generate each ID.
	const auto& schema = hs::db::Schema(hs::db::Role::Logs);
	const std::string target = schema.empty() ? "DATABASE()" : "'" + db.Escape(schema) + "'";
	auto result = db.QueryDatabase(
		"SELECT t.TABLE_NAME FROM information_schema.TABLES t JOIN information_schema.COLUMNS c "
		"ON c.TABLE_SCHEMA=BINARY t.TABLE_SCHEMA AND c.TABLE_NAME=BINARY t.TABLE_NAME "
		"WHERE t.TABLE_SCHEMA=BINARY " + target + " AND t.TABLE_NAME IN (" + names + ") "
		"AND c.TABLE_SCHEMA=BINARY " + target + " AND c.TABLE_NAME IN (" + names + ") "
		"AND t.TABLE_TYPE='BASE TABLE' AND t.ENGINE='InnoDB' "
		"AND c.COLUMN_NAME='id' AND c.EXTRA LIKE '%auto_increment%' "
		"AND FIND_IN_SET('NO_AUTO_VALUE_ON_ZERO',@@SESSION.sql_mode)=0", false);
	return result.Success() && result.RowCount() == targets.size();
}

} // namespace hs::events
