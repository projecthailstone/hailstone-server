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
#pragma once

// The Content section's reads (docs/server/management.md "Endpoints" and "Content section", slice M6): the
// table descriptors, a table's search, one row with its base_hash, and the rows that refer to one. Edits are change
// set rows (hs-control/changesets.h). Each runs on a worker's content connection.

#include "hs-control/changesets.h"

#include <map>
#include <string>

namespace hs::control::content {

using changesets::Answer;
using json = nlohmann::json;

// GET content/tables: every descriptor, its columns (types, NOT NULL, defaults, writable), key, label, search
// columns, references, how it goes live, and whether it is editable.
Answer TablesJson();

struct SearchRequest {
	std::string                        table;
	std::string                        q;       // the search columns: text with LIKE, numbers with =
	std::map<std::string, std::string> filters; // column = value (descriptor columns only)
	std::string                        zone;    // the descriptor's zone column
	uint32_t                           limit = 100; // 1-500
	uint64_t                           after = 0;   // the cursor: rows already given
};
// GET content/{table}: keys and labels, in key order.
Answer Search(Database& db, const SearchRequest& req);

// GET content/{table}/row?key=: the row (a document: {"document": ...}) and its base_hash.
Answer Row(Database& db, const std::string& table, const json& key);

// GET content/{table}/refs?key=: for every descriptor reference to this table, the rows naming this one (the first
// 100 of each, and how many, up to 1000).
Answer Refs(Database& db, const std::string& table, const json& key);

} // namespace hs::control::content
