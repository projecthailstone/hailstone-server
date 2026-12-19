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

// The quest checks (docs/server/management.md, "Lua check", slice M4b), run by POST quests/check, when a script
// row is put in a change set, and by the publish (where an error refuses it):
//
//   - Limits: a script is at most 1 MiB, its path at most 255 bytes and a ScriptStore::SafeKey.
//   - Syntax: a .lua path is compiled (never run) by a fresh lua_State with no libraries: luaL_loadbufferx(..., "t"),
//     the zone's Lua 5.5 (libs/lua), so what compiles here compiles in a zone ("global" is a reserved word). Other
//     files (mods/load_order.txt) are checked to be UTF-8.
//   - Header: where each script attaches after the change set (ScriptStore::AttachStem plus the path's extension;
//     a script without a literal header attaches by its own path). Two scripts on one place is a collision: a new
//     one is an error, one that was already there a warning. A changed script that attaches by its path gets a
//     warning. Modules (lua_modules/, plugins/, mods/) attach only by their path and never collide.
//     Other scripts' places use quest_scripts.attach where attach_sum equals the checksum; a stale row's header is
//     computed from its body (the caller reads those bodies).

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hs::control::quests {

constexpr size_t kMaxScriptBytes = 1024 * 1024;
constexpr size_t kMaxPathBytes   = 255;

struct Problem {
	std::string path;
	int         line  = 0;    // 0: the whole file
	std::string kind;         // "limit", "syntax", "utf8", "header"
	std::string message;
	bool        error = true; // false: a warning
};

// Limits and syntax of one script.
std::vector<Problem> CheckScript(const std::string& path, const std::string& body);

// The Lua compile alone: true when it compiles; else the line (0 when none was given) and the message.
bool CompileLua(const std::string& path, const std::string& body, int& line, std::string& message);

// Whether a key attaches only by its path (lua_modules/, plugins/, mods/).
bool ModulePath(const std::string& path);
// "qeynos2/Guard_Bob.lua" -> ".lua"
std::string ExtensionOf(const std::string& path);
// Where a script attaches: its header's stem plus its extension, or its own path.
std::string PlaceOf(const std::string& path, const std::string& stem);

// A stored script as the header check sees it.
struct Stored {
	std::string                path;
	std::string                checksum;
	std::optional<std::string> attach;     // quest_scripts.attach (NULL: never computed)
	std::optional<std::string> attach_sum; // the checksum attach was computed for
	std::optional<std::string> body;       // read by the caller for stale rows (attach_sum != checksum)
};
// Whether a stored row's attach cannot be used (it was computed for another body, or never).
bool StaleAttach(const Stored& s);

// The header check of a change set: `changes` maps each changed path to its new body, or nullopt for a delete.
std::vector<Problem> CheckHeaders(
	const std::map<std::string, std::optional<std::string>>& changes, const std::vector<Stored>& stored
);

} // namespace hs::control::quests
