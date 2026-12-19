#ifdef LUA_EQEMU

#include "zone/lua_regex.h"

#include "common/perl_regex.h"
#include "lua.hpp"

#include <cstdio>
#include <regex>
#include <string>
#include <string_view>

namespace {

// Return errors through an ordinary function return. lua_error jumps out of
// the callback, so call it only after destroying the C++ function's locals.
template<int (*Function)(lua_State*)>
int Checked(lua_State* L)
{
	const int results = Function(L);
	if (results < 0) return lua_error(L);
	return results;
}

hs::perlre::Regex Compile(lua_State* L, const char* rx, const char* flags)
{
	std::string error;
	auto re = hs::perlre::Compile(rx, flags, error);
	if (!re) {
		char message[512] = {};
		snprintf(message, sizeof(message), "bad regex /%.200s/: %.200s", rx, error.c_str());
		lua_pushstring(L, message);
	}
	return re;
}

int Match(lua_State* L)
{
	size_t len  = 0;
	const char* s = luaL_optlstring(L, 1, "", &len);
	const char* rx = luaL_checkstring(L, 2);
	const char* flags = luaL_optstring(L, 3, "");
	const auto re = Compile(L, rx, flags);
	if (!re) return -1;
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
	if (!re) return -1;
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
	if (!re) return -1;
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
	const bool awk = std::string_view(rx) == " ";
	const auto re = awk ? nullptr : Compile(L, rx, "");
	if (!awk && !re) return -1;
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
		{"match", Checked<Match>},
		{"matchall", Checked<MatchAll>},
		{"subst", Checked<Subst>},
		{"split", Checked<Split>},
		{nullptr, nullptr},
	};
	luaL_newlib(L, functions);
	return 1;
}

#endif
