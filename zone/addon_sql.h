#pragma once

// What a server add-on with the db capability may send the database (docs/server/addons.md "Database"): one
// statement on its own tables, whose names start addon_<name>_. An add-on writes {log} for its table "log"
// (ExpandAddonTables); the check then reads every table the statement names, in FROM, JOIN, INTO, UPDATE and the
// TABLE of CREATE, ALTER and DROP (and an index's ON), and refuses the statement if one is not the add-on's, or
// if it does anything else: more than one statement, comments, another database's tables, variables, files.

#include <string>
#include <string_view>

namespace hs {

// addon_<name>_, the name lower case with '-' as '_'.
std::string AddonTablePrefix(std::string_view addon_name);

// `sql` with each {table} as <prefix>table; false when a {..} is not a table name (1 to 48 of a-z 0-9 _).
bool ExpandAddonTables(std::string_view sql, std::string_view prefix, std::string& out, std::string* why);

// Whether the add-on whose tables start `prefix` may run `sql`; *why when not.
bool AddonSqlAllowed(std::string_view sql, std::string_view prefix, std::string* why);

} // namespace hs
