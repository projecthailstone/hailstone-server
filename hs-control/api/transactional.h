#pragma once

#include "common/database.h"
#include "common/database/db_roles.h"
#include "common/hs_audit.h"

#include <string>

namespace hs::control::api {

// Call inside the strict transaction, before writing anything. Open both
// tables first so metadata locks pin their definitions until commit/rollback.
// Pass a canonical table name from the handler, never an SQL expression.
inline bool Transactional(Database& db, const std::string& table)
{
	if (table.empty() || table == hs::audit::kTable ||
	    table.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) {
		return false;
	}

	// DBcore qualifies these names using the configured runtime/logs schemas.
	auto opened = db.QueryDatabase(
		"SELECT 1 FROM `" + table + "` CROSS JOIN `" + hs::audit::kTable + "` WHERE 0", false);
	if (!opened.Success()) return false;

	// Names in string literals are not rewritten. Resolve each role separately
	// so an old copy in the player schema cannot mask a split logs table.
	const auto match = [&](const std::string& name) {
		const auto& schema = hs::db::Schema(hs::db::TableRole(name));
		const std::string target = schema.empty() ? "DATABASE()" : "'" + db.Escape(schema) + "'";
		return "(TABLE_SCHEMA = BINARY " + target + " AND TABLE_NAME = BINARY '" + name + "')";
	};
	auto result = db.QueryDatabase(
		"SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_TYPE='BASE TABLE' AND ENGINE='InnoDB' AND (" +
		match(table) + " OR " + match(hs::audit::kTable) + ")", false);
	return result.Success() && result.RowCount() == 2;
}

} // namespace hs::control::api
