#pragma once

// The four databases (docs/server/databases.md): every table belongs to one role, by how it behaves.
//
//   Player   accounts, characters, inventory, money, corpses, bazaar, parcels, lockouts ... (losing it is unacceptable)
//   Content  NPCs, items, spells, loot, spawns, zones, quests (rebuilt from the git export; content_db)
//   Runtime  respawn timers, spawn conditions, temporary merchant stock, instances, dynamic zones (losing it resets
//            them)
//   Logs     player events, petitions, bug reports (losing it loses history only)
//
// Today the four are schemas on one MariaDB server, reached through one connection, so a query may join tables of
// different roles and a transaction may span them. A runtime or logs table is named in SQL through Table(), which
// gives "`<schema>`.`<table>`" once the server is split (eqemu_config.json server.database.runtime_schema and
// logs_schema) and the bare name before. `world database:split` moves the tables.

#include <string>
#include <string_view>
#include <vector>

namespace hs::db {

enum class Role { Player, Content, Runtime, Logs };

// The role of a table; Player for every table not listed elsewhere (the safe default: strictest durability).
Role TableRole(std::string_view table);
const char* RoleName(Role role);

// The tables of a role that move to their own schema (Runtime, Logs); empty for Player and Content.
const std::vector<std::string>& RoleTables(Role role);

// Where each role's tables live: an empty schema is the player schema (not split).
void Configure(std::string runtime_schema, std::string logs_schema);
const std::string& Schema(Role role);
bool Split();

// A table's name for SQL: schema-qualified when its role has its own schema, else the bare name.
std::string Table(std::string_view table);

// Rewrites `sql` for a split server: each bare name of a runtime or logs table (bare or in backticks, not inside a
// string literal or comment, not part of a dotted name) becomes `schema`.`table`. "instance_list.zone" stays as it
// is: MariaDB resolves a column by the table's own name. False, and `out` untouched, when nothing changed. Every
// query passes here (DBcore, prepared statements), so raw SQL and quest SQL need no change.
bool QualifyTables(std::string_view sql, std::string& out);

} // namespace hs::db
