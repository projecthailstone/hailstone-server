#ifdef LUA_EQEMU

#include "zone/lua_regex.h"

#include "common/perl_regex.h"
#include "lua.hpp"

#include <cstdio>
#include <regex>
#include <string>
#include <string_view>

namespace {

// Borrow the Lua argument strings until compilation finishes. An invalid pattern
// returns through Lua's longjmp, which must not skip C++ string destructors.
// The compiled pattern, or a Lua error naming it; held by the caller for the length of the call (the thread's cache
// may be cleared by a later compile)
hs::perlre::Regex Compile(lua_State* L, const char* rx, const char* flags)
{
	char message[512] = {};
	{
		std::string error;
		auto re = hs::perlre::Compile(rx, flags, error);
		if (re) {
			return re;
		}
		snprintf(message, sizeof(message), "bad regex /%.200s/: %.200s", rx, error.c_str());
	}
	luaL_error(L, "%s", message); // no C++ object of ours is alive across the longjmp
	return nullptr;
}

int Match(lua_State* L)
{
	size_t len  = 0;
	const char* s = luaL_optlstring(L, 1, "", &len);
	const char* rx = luaL_checkstring(L, 2);
	const char* flags = luaL_optstring(L, 3, "");
	const auto re = Compile(L, rx, flags);
	std::cmatch m;
	if (!hs::perlre::Search(s, s + len, *re, &m)) {
		lua_pushnil(L);
		return 1;
	}
	lua_createtable(L, static_cast<int>(m.size()), 1);
	for (size_t i = 0; i < m.size(); ++i) {
		if (m[i].matched) {
			lua_pushlstring(L, m[i].first, m[i].length());
		}
		else {
			lua_pushnil(L);
		}
		lua_rawseti(L, -2, static_cast<lua_Integer>(i));
	}
	return 1;
}

// a match in list context with /g: every match's groups (or the whole match when there are none), as one list
int MatchAll(lua_State* L)
{
	size_t len = 0;
	const char* s = luaL_optlstring(L, 1, "", &len);
	const char* rx = luaL_checkstring(L, 2);
	const char* flags = luaL_optstring(L, 3, "");
	const auto re = Compile(L, rx, flags);
	const std::string in(s, len);
	lua_newtable(L);
	if (!hs::perlre::Matchable(in.size())) {
		return 1;
	}
	lua_Integer n = 0;
	for (auto it = std::sregex_iterator(in.begin(), in.end(), *re); it != std::sregex_iterator(); ++it) {
		const auto& m = *it;
		if (m.size() <= 1) {
			const auto whole = m.str(0);
			lua_pushlstring(L, whole.data(), whole.size());
			lua_rawseti(L, -2, ++n);
			continue;
		}
		for (size_t i = 1; i < m.size(); ++i) {
			if (m[i].matched) {
				const auto g = m.str(i);
				lua_pushlstring(L, g.data(), g.size());
			}
			else {
				lua_pushboolean(L, 0); // undef: kept in place, P.s() makes it ""
			}
			lua_rawseti(L, -2, ++n);
		}
	}
	return 1;
}

int Subst(lua_State* L)
{
	size_t len = 0;
	const char* s = luaL_optlstring(L, 1, "", &len);
	const char* rx = luaL_checkstring(L, 2);
	const char* repl = luaL_checkstring(L, 3);
	const char* flags = luaL_optstring(L, 4, "");
	const auto re = Compile(L, rx, flags);
	// no input cap here (nor in split): subst and split work on text the quest builds (popup markup, qglobal lists),
	// and the cap is for what players type (common/perl_regex.h)
	const std::string in(s, len);
	const bool all = std::string_view(flags).find('g') != std::string_view::npos;
	int count = 0;
	for (auto it = std::sregex_iterator(in.begin(), in.end(), *re); it != std::sregex_iterator(); ++it) {
		++count;
		if (!all) break;
	}
	auto mode = all ? std::regex_constants::format_default : std::regex_constants::format_first_only;
	const auto out = std::regex_replace(in, *re, repl, mode);
	lua_pushlstring(L, out.data(), out.size());
	lua_pushinteger(L, count);
	return 2;
}

int Split(lua_State* L)
{
	const char* rx = luaL_checkstring(L, 1);
	size_t len = 0;
	const char* s = luaL_optlstring(L, 2, "", &len);
	const auto limit = luaL_optinteger(L, 3, 0);
	// Check the pattern before constructing any strings that a Lua error would bypass.
	const bool awk = std::string_view(rx) == " ";
	const auto re = awk ? nullptr : Compile(L, rx, "");
	const std::string in(s, len);
	lua_newtable(L);
	lua_Integer n = 0;
	auto push = [&](const std::string& field) {
		lua_pushlstring(L, field.data(), field.size());
		lua_rawseti(L, -2, ++n);
	};
	if (awk) { // awk mode: leading whitespace skipped, runs of whitespace separate
		size_t i = 0;
		while (i < in.size()) {
			while (i < in.size() && isspace(static_cast<unsigned char>(in[i]))) ++i;
			if (i >= in.size()) break;
			size_t j = i;
			while (j < in.size() && !isspace(static_cast<unsigned char>(in[j]))) ++j;
			push(in.substr(i, j - i));
			i = j;
		}
		return 1;
	}
	size_t start = 0;
	for (auto it = std::sregex_iterator(in.begin(), in.end(), *re); it != std::sregex_iterator(); ++it) {
		if (limit > 0 && n >= limit - 1) break;
		const auto pos = static_cast<size_t>(it->position());
		if (it->length() == 0) {
			if (pos >= in.size()) break;
			if (pos == 0) continue;
		}
		push(in.substr(start, pos - start));
		start = pos + it->length();
	}
	push(in.substr(start));
	if (limit <= 0) { // trailing empty fields go
		while (n > 0) {
			lua_rawgeti(L, -1, n);
			size_t l = 0;
			lua_tolstring(L, -1, &l);
			lua_pop(L, 1);
			if (l != 0) break;
			lua_pushnil(L);
			lua_rawseti(L, -2, n--);
		}
	}
	return 1;
}

} // namespace

int luaopen_perlre(lua_State* L)
{
	const luaL_Reg functions[] = {
		{"match", Match},
		{"matchall", MatchAll},
		{"subst", Subst},
		{"split", Split},
		{nullptr, nullptr},
	};
	luaL_newlib(L, functions);
	return 1;
}

#endif
