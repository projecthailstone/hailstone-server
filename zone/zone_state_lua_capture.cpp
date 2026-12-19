// Upvalue capture (docs/server/zone-state.md 3.9; slice S5-8). See zone_state_lua_capture.h.

#include "zone/zone_state_lua_capture.h"

#include "lua.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fmt/format.h>
#include <set>
#include <vector>

namespace hs::zone_state {

namespace {

constexpr const char *kBaselineKey = "hs.zs.baseline"; // registry: package -> {fns = {}, paths = {}, order = {}}
constexpr int         kMaxDepth    = 64;
constexpr size_t      kMaxBytes    = 4u << 20; // one script's values
constexpr int         kRefDepth    = 4;        // how deep PushRefs names the tables of modules and the global table
constexpr size_t      kRefTables   = 8192;     // and at most this many

bool IsIdentifier(std::string_view s)
{
	if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) {
		return false;
	}
	for (const char c : s) {
		if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) {
			return false;
		}
	}
	return true;
}

// A string key as a path step: .name for an identifier, else ["..."] with \ and " escaped (so no key can look like
// another step: "a.b", "x^y" and "<mt>" are quoted).
std::string StringStep(std::string_view s)
{
	if (IsIdentifier(s)) {
		return "." + std::string(s);
	}
	std::string out = "[\"";
	for (const char c : s) {
		if (c == '\\' || c == '"') {
			out.push_back('\\');
		}
		out.push_back(c);
	}
	out += "\"]";
	return out;
}

// The path of the script's global `name`: "g:name", or g:["..."] for a name that is not an identifier.
std::string GlobalPath(std::string_view name)
{
	return IsIdentifier(name) ? "g:" + std::string(name) : "g:" + StringStep(name);
}

// A table key the format can write (boolean, number, string), held in C++ so keys can be sorted (rule 5).
struct Key {
	int         rank = 0; // 0 boolean, 1 number, 2 string
	bool        b = false;
	bool        is_int = false;
	lua_Integer i = 0;
	double      d = 0;
	std::string s;

	bool operator<(const Key &o) const
	{
		if (rank != o.rank) {
			return rank < o.rank;
		}
		switch (rank) {
			case 0: return b < o.b;
			case 1:
				if (is_int && o.is_int) {
					return i < o.i;
				}
				return (is_int ? static_cast<long double>(i) : d) < (o.is_int ? static_cast<long double>(o.i) : o.d);
			default: return s < o.s;
		}
	}

	void Push(lua_State *L) const
	{
		switch (rank) {
			case 0: lua_pushboolean(L, b); break;
			case 1:
				if (is_int) {
					lua_pushinteger(L, i);
				} else {
					lua_pushnumber(L, d);
				}
				break;
			default: lua_pushlstring(L, s.data(), s.size()); break;
		}
	}

	// As a path step: .name for an identifier, ["..."] for another string, [1] for a number or boolean.
	std::string Step() const
	{
		switch (rank) {
			case 0: return b ? "[true]" : "[false]";
			case 1: return is_int ? fmt::format("[{}]", i) : fmt::format("[{}]", d);
			default: return StringStep(s);
		}
	}
};

// The keys of the table at `idx`, sorted; keys of another type are counted in `bad` (their type names).
std::vector<Key> SortedKeys(lua_State *L, int idx, std::vector<std::string> *bad = nullptr)
{
	idx = lua_absindex(L, idx);
	std::vector<Key> keys;
	lua_pushnil(L);
	while (lua_next(L, idx)) {
		lua_pop(L, 1);
		Key k;
		switch (lua_type(L, -1)) {
			case LUA_TBOOLEAN:
				k.rank = 0;
				k.b    = lua_toboolean(L, -1) != 0;
				break;
			case LUA_TNUMBER:
				k.rank = 1;
				if (lua_isinteger(L, -1)) {
					k.is_int = true;
					k.i      = lua_tointeger(L, -1);
				} else {
					k.d = lua_tonumber(L, -1);
				}
				break;
			case LUA_TSTRING: {
				size_t len = 0;
				const char *p = lua_tolstring(L, -1, &len); // a string key: lua_tolstring does not change it
				k.rank = 2;
				k.s.assign(p, len);
				break;
			}
			default:
				if (bad) {
					bad->push_back(luaL_typename(L, -1));
				}
				continue;
		}
		keys.push_back(std::move(k));
	}
	std::sort(keys.begin(), keys.end());
	return keys;
}

void PutVarintTo(std::string &out, uint64 v)
{
	PutVarint(out, v);
}

void PutString(std::string &out, char tag, std::string_view s)
{
	out.push_back(tag);
	PutVarint(out, s.size());
	out.append(s);
}

void PutFixed64(std::string &out, uint64 v)
{
	for (int i = 0; i < 8; ++i) {
		out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
	}
}

// Pushes registry[kBaselineKey][package] (nil when there is none).
void PushBaseline(lua_State *L, const std::string &package)
{
	lua_getfield(L, LUA_REGISTRYINDEX, kBaselineKey);
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		lua_pushnil(L);
		return;
	}
	lua_getfield(L, -1, package.c_str());
	lua_remove(L, -2);
}

// Reference names use only string keys. Skip constants before copying and sorting
// the names, including in the global table. Nested names refer only to tables.
std::vector<std::string> RefKeys(lua_State *L, int idx, bool root)
{
	std::vector<std::string> keys;
	lua_pushnil(L);
	while (lua_next(L, idx)) {
		const int type = lua_type(L, -1);
		if ((type == LUA_TTABLE || (root && (type == LUA_TFUNCTION || type == LUA_TUSERDATA))) &&
		    lua_type(L, -2) == LUA_TSTRING) {
			size_t len = 0;
			const char *key = lua_tolstring(L, -2, &len);
			keys.emplace_back(key, len);
		}
		lua_pop(L, 1);
	}
	std::sort(keys.begin(), keys.end());
	return keys;
}

// Pushes a table of the global table's values and the modules' tables and functions -> "G<name>" / "M<name>" (the
// global table itself -> "G"). The global table first, names in sorted order, so a value both reach has one name.
// Then the tables inside those tables, level by level (kRefDepth levels, kRefTables tables at most), by their string
// keys: "M<name>\0<key>\0<key>" (lua_records.h). A table a script keeps from a module (require("m").registry) is then
// written as that name and stays the module's table, shared with the other scripts that keep it.
void PushRefs(lua_State *L)
{
	lua_newtable(L);
	const int refs = lua_gettop(L);
	lua_newtable(L);
	int queue = lua_gettop(L); // i -> a named table to look into
	std::vector<std::string> queue_names;
	auto add = [&](int container, char tag) {
		for (const auto &k : RefKeys(L, container, true)) {
			lua_pushlstring(L, k.data(), k.size());
			lua_rawget(L, container);
			const int t = lua_type(L, -1);
			if (t == LUA_TTABLE || t == LUA_TFUNCTION || t == LUA_TUSERDATA) {
				lua_pushvalue(L, -1);
				lua_rawget(L, refs);
				const bool known = !lua_isnil(L, -1);
				lua_pop(L, 1);
				if (!known) {
					const std::string name = std::string(1, tag) + k;
					lua_pushvalue(L, -1);
					lua_pushlstring(L, name.data(), name.size());
					lua_rawset(L, refs);
					if (t == LUA_TTABLE && k.find('\0') == std::string::npos) {
						lua_pushvalue(L, -1);
						lua_rawseti(L, queue, static_cast<lua_Integer>(queue_names.size() + 1));
						queue_names.push_back(name);
					}
				}
			}
			lua_pop(L, 1);
		}
	};
	lua_pushglobaltable(L);
	lua_pushvalue(L, -1);
	lua_pushstring(L, "G");
	lua_rawset(L, refs);
	add(lua_gettop(L), 'G');
	lua_pop(L, 1);
	lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
	if (lua_istable(L, -1)) {
		add(lua_gettop(L), 'M');
	}
	lua_pop(L, 1);

	// the tables inside them, level by level, so the shortest name wins (only tables: a function deeper is the
	// script's own by its path, as before)
	size_t named = queue_names.size();
	for (int level = 1; level < kRefDepth && !queue_names.empty() && named < kRefTables; ++level) {
		lua_newtable(L);
		const int next = lua_gettop(L);
		std::vector<std::string> next_names;
		for (size_t q = 0; q < queue_names.size() && named < kRefTables; ++q) {
			lua_rawgeti(L, queue, static_cast<lua_Integer>(q + 1));
			const int t = lua_gettop(L);
			for (const auto &k : RefKeys(L, t, false)) {
				if (named >= kRefTables) {
					break;
				}
				if (k.find('\0') != std::string::npos) {
					continue;
				}
				lua_pushlstring(L, k.data(), k.size());
				lua_rawget(L, t);
				if (lua_type(L, -1) == LUA_TTABLE) {
					lua_pushvalue(L, -1);
					lua_rawget(L, refs);
					const bool known = !lua_isnil(L, -1);
					lua_pop(L, 1);
					if (!known) {
						std::string name = queue_names[q];
						name.push_back('\0');
						name += k;
						lua_pushvalue(L, -1);
						lua_pushlstring(L, name.data(), name.size());
						lua_rawset(L, refs);
						lua_pushvalue(L, -1);
						lua_rawseti(L, next, static_cast<lua_Integer>(next_names.size() + 1));
						next_names.push_back(std::move(name));
						++named;
					}
				}
				lua_pop(L, 1);
			}
			lua_pop(L, 1);
		}
		lua_replace(L, queue);
		queue_names = std::move(next_names);
	}
	lua_pop(L, 1); // the queue
}

// Pushes the value a 'G' / 'M' name (without its tag) gives: the first segment from `root` (the global table or
// package.loaded), then each next segment as a string key. False (nothing pushed) when a step is not there.
bool PushNamed(lua_State *L, int root, std::string_view name)
{
	root = lua_absindex(L, root);
	const size_t first = name.find('\0');
	const std::string_view head = name.substr(0, first);
	lua_pushlstring(L, head.data(), head.size());
	lua_rawget(L, root);
	std::string_view rest = first == std::string_view::npos ? std::string_view() : name.substr(first + 1);
	bool more = first != std::string_view::npos;
	while (more && !lua_isnil(L, -1)) {
		if (!lua_istable(L, -1)) {
			lua_pop(L, 1);
			return false;
		}
		const size_t z = rest.find('\0');
		const std::string_view seg = rest.substr(0, z);
		lua_pushlstring(L, seg.data(), seg.size());
		lua_rawget(L, -2);
		lua_remove(L, -2);
		more = z != std::string_view::npos;
		rest = more ? rest.substr(z + 1) : std::string_view();
	}
	if (lua_isnil(L, -1)) {
		lua_pop(L, 1);
		return false;
	}
	return true;
}

// The name refs gives the value at `idx`, or empty.
std::string RefOf(lua_State *L, int refs, int idx)
{
	idx = lua_absindex(L, idx);
	lua_pushvalue(L, idx);
	lua_rawget(L, refs);
	std::string out;
	if (lua_type(L, -1) == LUA_TSTRING) {
		size_t len = 0;
		const char *p = lua_tolstring(L, -1, &len); // names and paths may hold zero bytes
		out.assign(p, len);
	}
	lua_pop(L, 1);
	return out;
}

// The string t[value at idx], or empty.
std::string StringAt(lua_State *L, int t, int idx)
{
	idx = lua_absindex(L, idx);
	lua_pushvalue(L, idx);
	lua_rawget(L, t);
	std::string out;
	if (lua_type(L, -1) == LUA_TSTRING) {
		size_t len = 0;
		const char *p = lua_tolstring(L, -1, &len); // names and paths may hold zero bytes
		out.assign(p, len);
	}
	lua_pop(L, 1);
	return out;
}

bool IsGlobalTable(lua_State *L, int idx)
{
	idx = lua_absindex(L, idx);
	lua_pushglobaltable(L);
	const bool same = lua_rawequal(L, idx, -1) != 0;
	lua_pop(L, 1);
	return same;
}

// The baseline walk (LuaTakeBaseline): every function the script reaches, in the order found, under its first path.
struct BaselineWalk {
	lua_State  *L;
	int         refs, fns, paths, order, visited, dup;
	lua_Integer n = 0;

	void Fn(int idx, const std::string &path)
	{
		idx = lua_absindex(L, idx);
		if (!RefOf(L, refs, idx).empty()) {
			return;
		}
		lua_pushvalue(L, idx);
		lua_rawget(L, fns);
		const bool known = !lua_isnil(L, -1);
		lua_pop(L, 1);
		if (known) {
			return;
		}
		lua_pushlstring(L, path.data(), path.size());
		lua_rawget(L, paths);
		const bool taken = !lua_isnil(L, -1);
		lua_pop(L, 1);
		if (taken) {
			// another function has this path (two upvalues of one name): neither can be named by it
			lua_pushlstring(L, path.data(), path.size());
			lua_pushboolean(L, 1);
			lua_rawset(L, dup);
		}
		lua_pushvalue(L, idx);
		lua_pushlstring(L, path.data(), path.size());
		lua_rawset(L, fns);
		lua_pushlstring(L, path.data(), path.size());
		lua_pushvalue(L, idx);
		lua_rawset(L, paths);
		lua_pushvalue(L, idx);
		lua_rawseti(L, order, ++n);
	}

	void Value(int idx, const std::string &path, int depth)
	{
		idx = lua_absindex(L, idx);
		if (!lua_checkstack(L, 8)) {
			return;
		}
		switch (lua_type(L, idx)) {
			case LUA_TFUNCTION: Fn(idx, path); return;
			case LUA_TTABLE: break;
			default: return;
		}
		if (depth > kMaxDepth || !RefOf(L, refs, idx).empty()) {
			return;
		}
		lua_pushvalue(L, idx);
		lua_rawget(L, visited);
		const bool seen = !lua_isnil(L, -1);
		lua_pop(L, 1);
		if (seen) {
			return;
		}
		lua_pushvalue(L, idx);
		lua_pushboolean(L, 1);
		lua_rawset(L, visited);
		for (const auto &k : SortedKeys(L, idx)) {
			k.Push(L);
			lua_rawget(L, idx);
			Value(-1, path + k.Step(), depth + 1);
			lua_pop(L, 1);
		}
		if (lua_getmetatable(L, idx)) {
			Value(-1, path + "<mt>", depth + 1);
			lua_pop(L, 1);
		}
	}
};

// The writer of one script's values (format in common/zone_state/lua_records.h).
struct Writer {
	lua_State                     *L;
	const LuaObjectHooks          &hooks;
	int                           &registry_refs;
	int                            fns, seen, dup;
	uint64                         next_id = 0;
	size_t                         bytes = 0;
	std::vector<LuaRefusal>       &refused;

	// Scripts with only scalar values never need a walk of the VM's global and module tables.
	// Share one lookup table across all scripts of this capture, never across ticks or reloads.
	std::string NamedRef(int idx)
	{
		idx = lua_absindex(L, idx);
		if (registry_refs == LUA_NOREF) {
			PushRefs(L);
			registry_refs = luaL_ref(L, LUA_REGISTRYINDEX);
		}
		lua_rawgeti(L, LUA_REGISTRYINDEX, registry_refs);
		const auto name = RefOf(L, lua_gettop(L), idx);
		lua_pop(L, 1);
		return name;
	}

	void Refuse(std::string cause, const std::string &where)
	{
		refused.push_back({std::move(cause), where});
	}

	bool IsDup(const std::string &path)
	{
		lua_pushlstring(L, path.data(), path.size());
		lua_rawget(L, dup);
		const bool d = !lua_isnil(L, -1);
		lua_pop(L, 1);
		return d;
	}

	void Value(int idx, std::string &out, const std::string &where, int depth)
	{
		idx = lua_absindex(L, idx);
		if (!lua_checkstack(L, 8)) {
			Refuse(kLuaCauseTooDeep, where);
			out.push_back('n');
			return;
		}
		switch (lua_type(L, idx)) {
			case LUA_TNIL: out.push_back('n'); return;
			case LUA_TBOOLEAN: out.push_back(lua_toboolean(L, idx) ? 't' : 'f'); return;
			case LUA_TNUMBER:
				if (lua_isinteger(L, idx)) {
					out.push_back('i');
					PutVarintTo(out, ZigZag(static_cast<int64>(lua_tointeger(L, idx))));
				} else {
					const double d = lua_tonumber(L, idx);
					uint64 bits;
					std::memcpy(&bits, &d, sizeof(bits));
					out.push_back('d');
					PutFixed64(out, bits);
				}
				return;
			case LUA_TSTRING: {
				size_t len = 0;
				const char *p = lua_tolstring(L, idx, &len);
				PutString(out, 's', std::string_view(p, len));
				return;
			}
			case LUA_TTABLE: Table(idx, out, where, depth); return;
			case LUA_TFUNCTION: {
				if (const std::string ref = NamedRef(idx); !ref.empty()) {
					PutString(out, ref[0], std::string_view(ref).substr(1));
					return;
				}
				if (const std::string path = StringAt(L, fns, idx); !path.empty()) {
					if (IsDup(path)) {
						Refuse(kLuaCauseAmbiguous, where);
						out.push_back('n');
						return;
					}
					PutString(out, 'F', path);
					return;
				}
				Refuse(kLuaCauseFunction, where);
				out.push_back('n');
				return;
			}
			case LUA_TUSERDATA: {
				if (const std::string ref = NamedRef(idx); !ref.empty()) {
					PutString(out, ref[0], std::string_view(ref).substr(1));
					return;
				}
				LuaObjectRef r;
				std::string what = "userdata";
				if (hooks.to_ref && hooks.to_ref(L, idx, r, what)) {
					out.push_back('O');
					PutVarint(out, static_cast<uint8>(r.cls));
					PutVarint(out, r.entity_id);
					PutFixed64(out, r.uid);
					PutVarint(out, r.character_id);
					return;
				}
				Refuse(std::string(kLuaCauseUserdata) + ":" + what, where);
				out.push_back('n');
				return;
			}
			case LUA_TLIGHTUSERDATA:
				Refuse(kLuaCauseLightUser, where);
				out.push_back('n');
				return;
			case LUA_TTHREAD:
				Refuse(kLuaCauseCoroutine, where);
				out.push_back('n');
				return;
			default:
				Refuse(luaL_typename(L, idx), where);
				out.push_back('n');
				return;
		}
	}

	void Table(int idx, std::string &out, const std::string &where, int depth)
	{
		if (const std::string ref = NamedRef(idx); !ref.empty()) {
			PutString(out, ref[0], std::string_view(ref).substr(1));
			return;
		}
		lua_pushvalue(L, idx);
		lua_rawget(L, seen);
		if (lua_isinteger(L, -1)) {
			out.push_back('R');
			PutVarint(out, static_cast<uint64>(lua_tointeger(L, -1)));
			lua_pop(L, 1);
			return;
		}
		lua_pop(L, 1);
		if (depth >= kMaxDepth) {
			Refuse(kLuaCauseTooDeep, where);
			out.push_back('n');
			return;
		}
		if (bytes + out.size() > kMaxBytes) {
			Refuse(kLuaCauseTooLarge, where);
			out.push_back('n');
			return;
		}
		const uint64 id = ++next_id;
		lua_pushvalue(L, idx);
		lua_pushinteger(L, static_cast<lua_Integer>(id));
		lua_rawset(L, seen);

		std::vector<std::string> bad;
		const auto keys = SortedKeys(L, idx, &bad);
		for (const auto &b : bad) {
			Refuse(std::string(kLuaCauseKey) + ":" + b, where);
		}
		const bool has_mt = lua_getmetatable(L, idx) != 0; // pushes it
		const int mt = lua_gettop(L);
		out.push_back(has_mt ? 'U' : 'T');
		PutVarint(out, keys.size());
		for (const auto &k : keys) {
			k.Push(L);
			Value(-1, out, where, depth + 1);
			lua_rawget(L, idx);
			Value(-1, out, where + k.Step(), depth + 1);
			lua_pop(L, 1);
		}
		if (has_mt) {
			Value(mt, out, where + "<mt>", depth + 1);
			lua_pop(L, 1);
		}
	}
};

// Reads values (format in common/zone_state/lua_records.h) onto the stack.
struct Reader {
	lua_State            *L;
	const LuaObjectHooks &hooks;
	int                   ids, paths;
	lua_Integer           nid = 0;
	std::string_view      in;
	std::string           error;
	LuaApplyStats        &stats;

	bool Fail(std::string e)
	{
		if (error.empty()) {
			error = std::move(e);
		}
		return false;
	}

	bool String(std::string &out)
	{
		uint64 len = 0;
		if (!GetVarint(in, len) || len > in.size()) {
			return Fail("a string does not read");
		}
		out.assign(in.substr(0, static_cast<size_t>(len)));
		in.remove_prefix(static_cast<size_t>(len));
		return true;
	}

	bool Fixed64(uint64 &v)
	{
		if (in.size() < 8) {
			return Fail("a value runs past the end");
		}
		v = 0;
		for (int i = 0; i < 8; ++i) {
			v |= static_cast<uint64>(static_cast<uint8>(in[i])) << (8 * i);
		}
		in.remove_prefix(8);
		return true;
	}

	// Pushes one value; false (the stack is the caller's to reset) when it does not read.
	bool Value(int depth)
	{
		if (depth > kMaxDepth + 1 || !lua_checkstack(L, 8)) {
			return Fail("values nest too deep");
		}
		if (in.empty()) {
			return Fail("a value runs past the end");
		}
		const char tag = in.front();
		in.remove_prefix(1);
		switch (tag) {
			case 'n': lua_pushnil(L); return true;
			case 'f': lua_pushboolean(L, 0); return true;
			case 't': lua_pushboolean(L, 1); return true;
			case 'i': {
				uint64 v = 0;
				if (!GetVarint(in, v)) {
					return Fail("an integer does not read");
				}
				lua_pushinteger(L, static_cast<lua_Integer>(UnZigZag(v)));
				return true;
			}
			case 'd': {
				uint64 bits = 0;
				if (!Fixed64(bits)) {
					return false;
				}
				double d;
				std::memcpy(&d, &bits, sizeof(d));
				lua_pushnumber(L, d);
				return true;
			}
			case 's': {
				std::string s;
				if (!String(s)) {
					return false;
				}
				lua_pushlstring(L, s.data(), s.size());
				return true;
			}
			case 'T':
			case 'U': {
				uint64 count = 0;
				if (!GetVarint(in, count) || count > in.size()) {
					return Fail("a table does not read");
				}
				lua_createtable(L, 0, static_cast<int>(std::min<uint64>(count, 1024)));
				const int t = lua_gettop(L);
				lua_pushvalue(L, t);
				lua_rawseti(L, ids, ++nid);
				for (uint64 i = 0; i < count; ++i) {
					if (!Value(depth + 1)) {
						return false;
					}
					const int kt = lua_type(L, -1);
					if (kt != LUA_TBOOLEAN && kt != LUA_TNUMBER && kt != LUA_TSTRING) {
						return Fail("a table key is not a boolean, number or string");
					}
					if (kt == LUA_TNUMBER && std::isnan(lua_tonumber(L, -1))) {
						return Fail("a table key is NaN");
					}
					if (!Value(depth + 1)) {
						return false;
					}
					lua_rawset(L, t);
				}
				if (tag == 'U') {
					if (!Value(depth + 1)) {
						return false;
					}
					if (!lua_istable(L, -1)) {
						return Fail("a metatable is not a table");
					}
					lua_setmetatable(L, t);
				}
				return true;
			}
			case 'R': {
				uint64 id = 0;
				if (!GetVarint(in, id) || id == 0 || id > static_cast<uint64>(nid)) {
					return Fail("a back-reference to a table not read yet");
				}
				lua_rawgeti(L, ids, static_cast<lua_Integer>(id));
				return true;
			}
			case 'O': {
				uint64 cls = 0, entity = 0, uid = 0, character = 0;
				if (!GetVarint(in, cls) || !GetVarint(in, entity) || !Fixed64(uid) || !GetVarint(in, character)) {
					return Fail("a quest object does not read");
				}
				if (cls < 1 || cls > 7) {
					return Fail(fmt::format("a quest object of class {}", cls));
				}
				LuaObjectRef r;
				r.cls          = static_cast<LuaObjectClass>(cls);
				r.entity_id    = static_cast<uint16>(entity);
				r.uid          = uid;
				r.character_id = static_cast<uint32>(character);
				const int before = lua_gettop(L);
				const bool here = hooks.push ? hooks.push(L, r) : (lua_pushnil(L), false);
				if (lua_gettop(L) != before + 1) {
					lua_settop(L, before);
					lua_pushnil(L);
				}
				if (!here) {
					++stats.objects_gone;
				}
				return true;
			}
			case 'F': {
				std::string path;
				if (!String(path)) {
					return false;
				}
				lua_pushlstring(L, path.data(), path.size());
				lua_rawget(L, paths);
				if (lua_isnil(L, -1)) {
					return Fail("the script has no function " + path + " here");
				}
				return true;
			}
			case 'M': {
				std::string name;
				if (!String(name)) {
					return false;
				}
				lua_getfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
				if (!lua_istable(L, -1)) {
					return Fail("no module table");
				}
				const bool found = PushNamed(L, -1, name);
				lua_remove(L, found ? -2 : -1);
				if (!found) {
					std::replace(name.begin(), name.end(), '\0', '.');
					return Fail("module " + name + " is not loaded here");
				}
				return true;
			}
			case 'G': {
				std::string name;
				if (!String(name)) {
					return false;
				}
				lua_pushglobaltable(L);
				if (name.empty()) {
					return true;
				}
				const bool found = PushNamed(L, -1, name);
				lua_remove(L, found ? -2 : -1);
				if (!found) {
					std::replace(name.begin(), name.end(), '\0', '.');
					return Fail("the global table has no " + name + " here");
				}
				return true;
			}
			default:
				return Fail(fmt::format("unknown value tag {:#04x}", static_cast<uint8>(tag)));
		}
	}
};

// The index of `fn`'s upvalue `name`, or 0 (none, or two of that name).
int UpvalueIndex(lua_State *L, int fn, const std::string &name)
{
	int found = 0;
	for (int i = 1;; ++i) {
		const char *n = lua_getupvalue(L, fn, i);
		if (!n) {
			break;
		}
		lua_pop(L, 1);
		if (name == n) {
			if (found) {
				return 0;
			}
			found = i;
		}
	}
	return found;
}

} // namespace

void LuaTakeBaseline(lua_State *L, const std::string &package)
{
	const int top = lua_gettop(L);
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	if (!lua_istable(L, -1)) {
		lua_settop(L, top);
		return;
	}
	const int env = lua_gettop(L);

	lua_getfield(L, LUA_REGISTRYINDEX, kBaselineKey);
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		lua_newtable(L);
		lua_pushvalue(L, -1);
		lua_setfield(L, LUA_REGISTRYINDEX, kBaselineKey);
	}
	const int all = lua_gettop(L);

	lua_newtable(L); // B
	const int b = lua_gettop(L);
	lua_newtable(L);
	lua_pushvalue(L, -1);
	lua_setfield(L, b, "fns");
	const int fns = lua_gettop(L);
	lua_newtable(L);
	lua_pushvalue(L, -1);
	lua_setfield(L, b, "paths");
	const int paths = lua_gettop(L);
	lua_newtable(L);
	lua_pushvalue(L, -1);
	lua_setfield(L, b, "order");
	const int order = lua_gettop(L);
	lua_newtable(L);
	lua_pushvalue(L, -1);
	lua_setfield(L, b, "dup");
	const int dup = lua_gettop(L);
	PushRefs(L);
	const int refs = lua_gettop(L);
	lua_newtable(L);
	const int visited = lua_gettop(L);
	lua_pushvalue(L, env);
	lua_pushboolean(L, 1);
	lua_rawset(L, visited);

	BaselineWalk w{L, refs, fns, paths, order, visited, dup};
	const auto env_keys = SortedKeys(L, env);
	for (const auto &k : env_keys) {
		if (k.rank != 2) {
			continue;
		}
		k.Push(L);
		lua_rawget(L, env);
		if (!(k.s == "__index" && IsGlobalTable(L, -1))) {
			w.Value(-1, GlobalPath(k.s), 0);
		}
		lua_pop(L, 1);
	}
	for (lua_Integer i = 1; i <= w.n; ++i) {
		lua_rawgeti(L, order, i);
		const int fn = lua_gettop(L);
		if (!lua_iscfunction(L, fn)) {
			const std::string path = StringAt(L, fns, fn);
			for (int j = 1;; ++j) {
				const char *name = lua_getupvalue(L, fn, j);
				if (!name) {
					break;
				}
				if (std::strcmp(name, "_ENV") != 0) {
					w.Value(-1, path + "^" + name, 0);
				}
				lua_pop(L, 1);
			}
		}
		lua_pop(L, 1);
	}

	// The globals that are the script's own functions as the load made them (gfns: 1.. -> name, in name order): a
	// capture writes a nil for one a handler removed (event_say = nil), as a load would bring it back.
	lua_newtable(L);
	const int gfns = lua_gettop(L);
	lua_Integer g = 0;
	for (const auto &k : env_keys) {
		if (k.rank != 2) {
			continue;
		}
		k.Push(L);
		lua_rawget(L, env);
		const bool own = lua_type(L, -1) == LUA_TFUNCTION && StringAt(L, fns, -1) == GlobalPath(k.s);
		lua_pop(L, 1);
		if (own) {
			lua_pushlstring(L, k.s.data(), k.s.size());
			lua_rawseti(L, gfns, ++g);
		}
	}
	lua_setfield(L, b, "gfns");

	lua_pushvalue(L, b);
	lua_setfield(L, all, package.c_str());
	lua_settop(L, top);
}

bool LuaHasBaseline(lua_State *L, const std::string &package)
{
	PushBaseline(L, package);
	const bool has = lua_istable(L, -1);
	lua_pop(L, 1);
	return has;
}

int LuaKeepScript(lua_State *L, const std::string &package)
{
	lua_createtable(L, 2, 0);
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	lua_rawseti(L, -2, 1);
	PushBaseline(L, package);
	lua_rawseti(L, -2, 2);
	return luaL_ref(L, LUA_REGISTRYINDEX);
}

void LuaRestoreScript(lua_State *L, const std::string &package, int kept)
{
	if (kept == LUA_NOREF || kept == LUA_REFNIL) {
		return;
	}
	const int top = lua_gettop(L);
	lua_rawgeti(L, LUA_REGISTRYINDEX, kept);
	const int k = lua_gettop(L);
	lua_rawgeti(L, k, 1);
	lua_setfield(L, LUA_REGISTRYINDEX, package.c_str());
	lua_getfield(L, LUA_REGISTRYINDEX, kBaselineKey);
	if (lua_istable(L, -1)) {
		lua_rawgeti(L, k, 2);
		lua_setfield(L, -2, package.c_str());
	}
	lua_settop(L, top);
	luaL_unref(L, LUA_REGISTRYINDEX, kept);
}

void LuaReleaseScript(lua_State *L, int kept)
{
	luaL_unref(L, LUA_REGISTRYINDEX, kept);
}

LuaCapture::LuaCapture(lua_State *L, LuaObjectHooks hooks) : L_(L), hooks_(std::move(hooks))
{
}

LuaCapture::~LuaCapture()
{
	luaL_unref(L_, LUA_REGISTRYINDEX, refs_);
}

void LuaCapture::Capture(const std::string &package, LuaScriptRecord &out)
{
	out.entries.clear();
	out.refused.clear();
	lua_State *L = L_;
	const int top = lua_gettop(L);
	if (!lua_checkstack(L, 32)) {
		return;
	}
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	const int env = lua_gettop(L);
	PushBaseline(L, package);
	const int b = lua_gettop(L);
	if (!lua_istable(L, env) || !lua_istable(L, b)) {
		lua_settop(L, top);
		return;
	}
	lua_getfield(L, b, "fns");
	const int fns = lua_gettop(L);
	lua_getfield(L, b, "order");
	const int order = lua_gettop(L);
	lua_getfield(L, b, "dup");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		lua_newtable(L);
	}
	const int dup = lua_gettop(L);
	lua_getfield(L, b, "gfns");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		lua_newtable(L);
	}
	const int gfns = lua_gettop(L);
	lua_newtable(L);
	const int seen = lua_gettop(L);

	Writer w{L, hooks_, refs_, fns, seen, dup, 0, 0, out.refused};

	// The globals, by name.
	std::vector<std::string> bad;
	const auto keys = SortedKeys(L, env, &bad);
	for (const auto &t : bad) {
		w.Refuse(std::string(kLuaCauseKey) + ":" + t, "global");
	}
	for (const auto &k : keys) {
		if (k.rank != 2) {
			w.Refuse(std::string(kLuaCauseKey) + ":" + (k.rank == 0 ? "boolean" : "number"), "global" + k.Step());
			continue;
		}
		k.Push(L);
		lua_rawget(L, env);
		const int v = lua_gettop(L);
		const bool skip = (k.s == "__index" && IsGlobalTable(L, v)) ||
			(lua_type(L, v) == LUA_TFUNCTION && StringAt(L, fns, v) == GlobalPath(k.s) && !w.IsDup(GlobalPath(k.s)));
		if (!skip) {
			LuaEntry e;
			e.kind = LuaEntryKind::kGlobal;
			e.name = k.s;
			w.Value(v, e.value, "global " + k.s, 0);
			w.bytes += e.value.size();
			out.entries.push_back(std::move(e));
		}
		lua_settop(L, seen);
	}
	// The script's own global functions a handler removed: a nil each (a load runs the chunk, which makes them again).
	const lua_Integer ng = static_cast<lua_Integer>(lua_rawlen(L, gfns));
	for (lua_Integer i = 1; i <= ng; ++i) {
		lua_rawgeti(L, gfns, i);
		size_t len = 0;
		const char *p = lua_tolstring(L, -1, &len);
		const std::string name = p ? std::string(p, len) : std::string();
		lua_pop(L, 1);
		if (name.empty()) {
			continue;
		}
		lua_pushlstring(L, name.data(), name.size());
		lua_rawget(L, env);
		const bool gone = lua_isnil(L, -1);
		lua_pop(L, 1);
		if (gone) {
			LuaEntry e;
			e.kind = LuaEntryKind::kGlobal;
			e.name = name;
			e.value.push_back('n');
			out.entries.push_back(std::move(e));
		}
	}

	// The upvalues of the script's functions, in the order the baseline found the functions; a shared one once.
	std::set<const void *> cells;
	const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, order));
	for (lua_Integer i = 1; i <= n; ++i) {
		lua_rawgeti(L, order, i);
		const int fn = lua_gettop(L);
		if (!lua_isfunction(L, fn) || lua_iscfunction(L, fn)) {
			lua_settop(L, seen);
			continue;
		}
		const std::string path = StringAt(L, fns, fn);
		const bool ambiguous = w.IsDup(path);
		std::set<std::string> names;
		for (int j = 1;; ++j) {
			const char *name = lua_getupvalue(L, fn, j);
			if (!name) {
				break;
			}
			const int v = lua_gettop(L);
			const std::string nm = name;
			if (!names.insert(nm).second) {
				w.Refuse(kLuaCauseUpvalueName, "upvalue " + path + "^" + nm);
			}
			const void *cell = lua_upvalueid(L, fn, j);
			if (nm == "_ENV" || !cells.insert(cell).second ||
				(lua_type(L, v) == LUA_TFUNCTION && StringAt(L, fns, v) == path + "^" + nm && !w.IsDup(path + "^" + nm))) {
				lua_settop(L, fn);
				continue;
			}
			if (ambiguous) {
				// a load could not tell which function this upvalue belongs to
				w.Refuse(kLuaCauseAmbiguous, "upvalue " + path + "^" + nm);
				lua_settop(L, fn);
				continue;
			}
			LuaEntry e;
			e.kind     = LuaEntryKind::kUpvalue;
			e.function = path;
			e.name     = nm;
			w.Value(v, e.value, "upvalue " + path + "^" + nm, 0);
			w.bytes += e.value.size();
			out.entries.push_back(std::move(e));
			lua_settop(L, fn);
		}
		lua_settop(L, seen);
	}
	if (w.bytes > kMaxBytes && out.refused.empty()) {
		w.Refuse(kLuaCauseTooLarge, "script");
	}
	if (!out.refused.empty()) {
		out.entries.clear();
	}
	lua_settop(L, top);
}

bool LuaCapture::Apply(const LuaScriptRecord &r, LuaApplyStats &stats, std::string &error)
{
	lua_State *L = L_;
	const int top = lua_gettop(L);
	auto fail = [&](std::string e) {
		error = std::move(e);
		lua_settop(L, top);
		return false;
	};
	if (!lua_checkstack(L, 32)) {
		return fail("no Lua stack");
	}
	lua_getfield(L, LUA_REGISTRYINDEX, r.package.c_str());
	const int env = lua_gettop(L);
	if (!lua_istable(L, env)) {
		return fail("script " + r.package + " is not loaded");
	}
	PushBaseline(L, r.package);
	const int b = lua_gettop(L);
	if (!lua_istable(L, b)) {
		return fail("script " + r.package + " has no baseline (its load failed)");
	}
	lua_getfield(L, b, "fns");
	const int fns = lua_gettop(L);
	lua_getfield(L, b, "paths");
	const int paths = lua_gettop(L);
	lua_newtable(L);
	const int ids = lua_gettop(L);
	lua_newtable(L);
	const int vals = lua_gettop(L);
	lua_newtable(L);
	const int targets = lua_gettop(L); // per upvalue entry: its function

	// 1. Every value, and every upvalue's place, before anything changes.
	LuaApplyStats counted;
	Reader rd{L, hooks_, ids, paths, 0, {}, {}, counted};
	std::vector<int> up_index(r.entries.size(), 0);
	for (size_t k = 0; k < r.entries.size(); ++k) {
		const auto &e = r.entries[k];
		rd.in = e.value;
		const int before = lua_gettop(L);
		if (!rd.Value(0)) {
			return fail("value " + (e.function.empty() ? e.name : e.function + "^" + e.name) + ": " + rd.error);
		}
		if (!rd.in.empty()) {
			return fail("value " + e.name + " has bytes after its end");
		}
		lua_rawseti(L, vals, static_cast<lua_Integer>(k + 1));
		lua_settop(L, before);
		if (e.kind == LuaEntryKind::kUpvalue) {
			lua_pushlstring(L, e.function.data(), e.function.size());
			lua_rawget(L, paths);
			if (!lua_isfunction(L, -1) || lua_iscfunction(L, -1)) {
				return fail("the script has no function " + e.function + " here");
			}
			up_index[k] = UpvalueIndex(L, lua_gettop(L), e.name);
			if (up_index[k] == 0) {
				return fail("function " + e.function + " has no single upvalue " + e.name + " here");
			}
			lua_rawseti(L, targets, static_cast<lua_Integer>(k + 1));
		}
	}

	// 2. The globals: the record's, and those it does not name (that a capture would have written) removed.
	std::set<std::string> named;
	for (size_t k = 0; k < r.entries.size(); ++k) {
		const auto &e = r.entries[k];
		if (e.kind != LuaEntryKind::kGlobal) {
			continue;
		}
		named.insert(e.name);
		lua_pushlstring(L, e.name.data(), e.name.size());
		lua_rawgeti(L, vals, static_cast<lua_Integer>(k + 1));
		lua_rawset(L, env);
		++stats.globals;
	}
	for (const auto &k : SortedKeys(L, env)) {
		if (k.rank != 2 || named.count(k.s)) {
			continue;
		}
		k.Push(L);
		lua_rawget(L, env);
		const bool keep = (k.s == "__index" && IsGlobalTable(L, -1)) ||
			(lua_type(L, -1) == LUA_TFUNCTION && StringAt(L, fns, -1) == GlobalPath(k.s));
		lua_pop(L, 1);
		if (!keep) {
			k.Push(L);
			lua_pushnil(L);
			lua_rawset(L, env);
			++stats.cleared;
		}
	}

	// 3. The upvalues.
	for (size_t k = 0; k < r.entries.size(); ++k) {
		if (r.entries[k].kind != LuaEntryKind::kUpvalue) {
			continue;
		}
		lua_rawgeti(L, targets, static_cast<lua_Integer>(k + 1));
		lua_rawgeti(L, vals, static_cast<lua_Integer>(k + 1));
		lua_setupvalue(L, -2, up_index[k]);
		lua_pop(L, 1);
		++stats.upvalues;
	}
	stats.objects_gone += counted.objects_gone;
	lua_settop(L, top);
	return true;
}

bool LuaCapture::NameFunction(const std::string &package, int index, std::string &name, std::string &cause)
{
	lua_State *L = L_;
	name.clear();
	index = lua_absindex(L, index);
	if (lua_type(L, index) != LUA_TFUNCTION) {
		cause = "not a function";
		return false;
	}
	const int top = lua_gettop(L);
	if (!lua_checkstack(L, 16)) {
		cause = "no Lua stack";
		return false;
	}
	PushBaseline(L, package);
	const int b = lua_gettop(L);
	if (!lua_istable(L, b)) {
		lua_settop(L, top);
		cause = "not loaded";
		return false;
	}
	lua_getfield(L, b, "fns");
	const int fns = lua_gettop(L);
	lua_getfield(L, b, "dup");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		lua_newtable(L);
	}
	const int dup = lua_gettop(L);
	lua_newtable(L);
	const int seen = lua_gettop(L);
	std::vector<LuaRefusal> refused;
	Writer w{L, hooks_, refs_, fns, seen, dup, 0, 0, refused};
	w.Value(index, name, "function", 0);
	lua_settop(L, top);
	if (!refused.empty()) {
		cause = refused.front().cause;
		name.clear();
		return false;
	}
	if (name.empty() || (name[0] != 'F' && name[0] != 'G' && name[0] != 'M')) {
		cause = kLuaCauseFunction;
		name.clear();
		return false;
	}
	return true;
}

bool LuaCapture::PushFunction(const std::string &package, std::string_view name, std::string &error)
{
	lua_State *L = L_;
	const int top = lua_gettop(L);
	if (!lua_checkstack(L, 16)) {
		error = "no Lua stack";
		return false;
	}
	if (name.empty() || (name[0] != 'F' && name[0] != 'G' && name[0] != 'M')) {
		error = "not a function name";
		return false;
	}
	PushBaseline(L, package);
	const int b = lua_gettop(L);
	if (!lua_istable(L, b)) {
		lua_settop(L, top);
		error = "script " + package + " is not loaded";
		return false;
	}
	lua_getfield(L, b, "paths");
	const int paths = lua_gettop(L);
	lua_newtable(L);
	const int ids = lua_gettop(L);
	LuaApplyStats stats;
	Reader rd{L, hooks_, ids, paths, 0, name, {}, stats};
	if (!rd.Value(0) || !rd.in.empty() || lua_type(L, -1) != LUA_TFUNCTION) {
		error = rd.error.empty() ? "it is not a function here" : rd.error;
		lua_settop(L, top);
		return false;
	}
	lua_replace(L, top + 1);
	lua_settop(L, top + 1);
	return true;
}

} // namespace hs::zone_state
