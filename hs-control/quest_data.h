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

// The quest data editors' reads (docs/server/management.md slice M9, quest-data.md section 9): the GUI's
// conversation and turn-in editors list the drafts, draw their forms from the kind registry's JSON Schema, and check a
// document as it is typed. Edits are hs_quest change set rows (the Q9 document descriptor: base_hash, review, audit);
// nothing here writes.
//
//   GET quest-data?q=&after=&limit=   the drafts: name, title, enabled, say and trade rule counts, updated_at/_by
//   GET quest-data/schema             quest-data:schema (common/quest_data_kinds.h SchemaJson), as JSON
//   POST quest-data/check {document}  quest-data:check of one document: structure (the canonical form), compile,
//                                     references against the content tables now; and the scripts that name it

#include "hs-control/changesets.h"

#include "common/quest_data_refs.h"

#include <string>
#include <string_view>
#include <vector>

namespace hs::control::questdata {

using changesets::Answer;
using json = nlohmann::json;

constexpr size_t kMaxDocumentBytes = 1024 * 1024; // a check's document (the body limit is 8 MiB)

// One document's check, without a database: Canonicalize (Q1's structure; refused: no compile), Compile, and
// CheckReferences through `lookup` (none: references not checked). The answer's body:
//   {name, ok, canonical (null when the structure is refused), base_hash, errors[], warnings[], has_say, has_trade,
//    hooks[], compiled_bytes, references: bool}
// `ok` is false with any error. A lookup that fails is an error of the answer (500), not of the document.
Answer CheckDocument(std::string_view document, hs::quests::data::RefLookup* lookup);

// The scripts that name `name` with quest.data("NAME") (ScriptStore::DataName of each candidate's body).
Answer ScriptsNaming(Database& db, const std::string& name, std::vector<std::string>& out);

// POST quest-data/check: CheckDocument with the content tables (DbRefLookup) plus {scripts: [paths]}.
Answer Check(Database& db, const std::string& document);

// GET quest-data
Answer List(Database& db, const std::string& q, uint32_t limit, uint64_t after);

// GET quest-data/schema
Answer Schema();

} // namespace hs::control::questdata
