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
#include "hs-control/quests/lua_check.h"

#include "common/database/script_store.h"

#include "fmt/format.h"
#include "lua.hpp"

#include <cstdlib>
#include <set>

namespace hs::control::quests {

namespace {

// Whether `s` is UTF-8 (no overlongs, no surrogates, at most U+10FFFF).
bool ValidUtf8(const std::string& s)
{
	size_t i = 0;
	while (i < s.size()) {
		const auto c = static_cast<unsigned char>(s[i]);
		if (c < 0x80) {
			++i;
			continue;
		}
		size_t   n   = 0;
		uint32_t cp  = 0;
		uint32_t min = 0;
		if ((c & 0xe0) == 0xc0) { n = 1; cp = c & 0x1f; min = 0x80; }
		else if ((c & 0xf0) == 0xe0) { n = 2; cp = c & 0x0f; min = 0x800; }
		else if ((c & 0xf8) == 0xf0) { n = 3; cp = c & 0x07; min = 0x10000; }
		else {
			return false;
		}
		for (size_t k = 1; k <= n; ++k) {
			if (i + k >= s.size()) {
				return false;
			}
			const auto cc = static_cast<unsigned char>(s[i + k]);
			if ((cc & 0xc0) != 0x80) {
				return false;
			}
			cp = (cp << 6) | (cc & 0x3f);
		}
		if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
			return false;
		}
		i += n + 1;
	}
	return true;
}

// "path:12: message" -> 12 and "message" (the chunk name may be shortened by Lua: the first ":<digits>:" is used).
void SplitLuaError(const std::string& text, int& line, std::string& message)
{
	line    = 0;
	message = text;
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] != ':') {
			continue;
		}
		size_t j = i + 1;
		while (j < text.size() && text[j] >= '0' && text[j] <= '9') {
			++j;
		}
		if (j > i + 1 && j < text.size() && text[j] == ':') {
			line    = std::atoi(text.substr(i + 1, j - i - 1).c_str());
			message = text.substr(j + 1);
			if (!message.empty() && message[0] == ' ') {
				message.erase(0, 1);
			}
			return;
		}
	}
}

} // namespace

bool CompileLua(const std::string& path, const std::string& body, int& line, std::string& message)
{
	line = 0;
	message.clear();
	lua_State* L = luaL_newstate(); // no libraries: nothing is run, the chunk is only compiled
	if (!L) {
		message = "the Lua state could not be made";
		return false;
	}
	const std::string chunk = "@" + path;
	const int         rc    = luaL_loadbufferx(L, body.data(), body.size(), chunk.c_str(), "t");
	bool              ok    = rc == LUA_OK;
	if (!ok) {
		const char* err = lua_tostring(L, -1);
		SplitLuaError(err ? err : "unknown error", line, message);
	}
	lua_close(L);
	return ok;
}

std::vector<Problem> CheckScript(const std::string& path, const std::string& body)
{
	std::vector<Problem> out;
	const auto add = [&](int line, const char* kind, std::string message, bool error = true) {
		out.push_back(Problem{path, line, kind, std::move(message), error});
	};
	if (path.empty() || path.size() > kMaxPathBytes) {
		add(0, "limit", fmt::format("a path is 1 to {} bytes", kMaxPathBytes));
	}
	else if (!hs::quests::ScriptStore::SafeKey(path)) {
		add(0, "limit", "the path must be relative, inside the quests folder, with no hidden part or \"..\"");
	}
	if (body.size() > kMaxScriptBytes) {
		add(0, "limit", fmt::format("a script is at most {} bytes (this one is {})", kMaxScriptBytes, body.size()));
		return out; // not compiled
	}
	if (ExtensionOf(path) == ".lua") {
		int         line = 0;
		std::string message;
		if (!CompileLua(path, body, line, message)) {
			add(line, "syntax", message);
		}
	}
	else if (!ValidUtf8(body)) {
		add(0, "utf8", "the file is not UTF-8");
	}
	return out;
}

bool ModulePath(const std::string& path)
{
	return path.rfind("lua_modules/", 0) == 0 || path.rfind("plugins/", 0) == 0 || path.rfind("mods/", 0) == 0;
}

std::string ExtensionOf(const std::string& path)
{
	const auto slash = path.rfind('/');
	const auto dot   = path.rfind('.');
	return dot == std::string::npos || (slash != std::string::npos && dot < slash) ? std::string() : path.substr(dot);
}

std::string PlaceOf(const std::string& path, const std::string& stem)
{
	return stem.empty() || ModulePath(path) ? path : stem + ExtensionOf(path);
}

bool StaleAttach(const Stored& s)
{
	return !s.attach || !s.attach_sum || *s.attach_sum != s.checksum;
}

std::vector<Problem> CheckHeaders(
	const std::map<std::string, std::optional<std::string>>& changes, const std::vector<Stored>& stored)
{
	// where every script attaches, before and after the change set
	std::map<std::string, std::string> before; // path -> place
	for (const auto& s : stored) {
		if (ModulePath(s.path)) {
			continue;
		}
		std::string stem;
		if (!StaleAttach(s)) {
			stem = *s.attach;
		}
		else if (s.body) {
			stem = hs::quests::ScriptStore::AttachStem(*s.body);
		}
		before[s.path] = PlaceOf(s.path, stem);
	}
	std::map<std::string, std::string> after = before;
	std::map<std::string, bool>        by_path; // changed scripts that attach by their path
	for (const auto& [path, body] : changes) {
		if (!body) {
			after.erase(path);
			continue;
		}
		if (ModulePath(path)) {
			after.erase(path);
			continue;
		}
		const auto stem = hs::quests::ScriptStore::AttachStem(*body);
		after[path]     = PlaceOf(path, stem);
		by_path[path]   = stem.empty();
	}

	const auto group = [](const std::map<std::string, std::string>& places) {
		std::map<std::string, std::set<std::string>> at;
		for (const auto& [path, place] : places) {
			at[place].insert(path);
		}
		return at;
	};
	const auto before_at = group(before);
	const auto after_at  = group(after);

	std::vector<Problem> out;
	for (const auto& [path, plain] : by_path) {
		if (plain && ExtensionOf(path) == ".lua") {
			out.push_back(Problem{
				path, 0, "header",
				"no quest.<kind>(...) header with a literal target: the script attaches by its path", false
			});
		}
	}
	for (const auto& [place, paths] : after_at) {
		if (paths.size() < 2) {
			continue;
		}
		bool touched = false;
		for (const auto& p : paths) {
			touched = touched || changes.count(p);
		}
		if (!touched) {
			continue; // not this change set's
		}
		const auto was = before_at.find(place);
		// the same scripts already shared the place: an old collision
		bool old = was != before_at.end() && was->second.size() >= 2;
		if (old) {
			for (const auto& p : paths) {
				old = old && was->second.count(p);
			}
		}
		std::string names;
		for (const auto& p : paths) {
			names += (names.empty() ? "" : ", ") + p;
		}
		for (const auto& p : paths) {
			if (!changes.count(p)) {
				continue;
			}
			out.push_back(Problem{
				p, 0, "header",
				fmt::format(
					"{} scripts attach to {}: {}{}", paths.size(), place, names,
					old ? " (already so before this change set)" : "; a zone would use only the first"
				),
				!old
			});
		}
	}
	return out;
}

} // namespace hs::control::quests
