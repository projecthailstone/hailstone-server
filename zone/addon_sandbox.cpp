#include "zone/addon_sandbox.h"

#include "common/hs_db_unit.h"

#include "lua.hpp"
#include "zone/lua_phase.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>

namespace hs {

namespace {
thread_local uint64_t t_sandbox_calls = 0;
}

uint64_t AddonSandbox::ThreadCalls()
{
	return t_sandbox_calls;
}

namespace {

constexpr const char* kLoadedKey     = "hailstorm.loaded";
constexpr const char* kMatchCheckKey = "hailstone.match_check"; // the vendored Lua's (libs/lua/lstrlib.c)
constexpr std::size_t kMaxFile       = 1u << 20;
constexpr int kHookCount             = 1000;

// A module name: a.b.c of letters, digits and '_'.
bool module_name_ok(std::string_view name)
{
	if (name.empty() || name.size() > 100 || name.front() == '.' || name.back() == '.') return false;
	char prev = 0;
	for (char c : name) {
		bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
		if (!ok || (c == '.' && prev == '.')) return false;
		prev = c;
	}
	return true;
}

// A path inside the add-on's folder: parts of letters, digits, '_', '-' and '.', none of them "." or "..".
bool relative_path_ok(std::string_view path)
{
	if (path.empty() || path.size() > 200 || path.front() == '/') return false;
	std::size_t at = 0;
	while (at <= path.size()) {
		auto slash = path.find('/', at);
		auto part  = path.substr(at, slash == std::string_view::npos ? std::string_view::npos : slash - at);
		if (part.empty() || part == "." || part == "..") return false;
		for (char c : part) {
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
			      c == '-' || c == '.'))
				return false;
		}
		if (slash == std::string_view::npos) break;
		at = slash + 1;
	}
	return true;
}

int traceback(lua_State* L)
{
	const char* msg = lua_tostring(L, 1);
	if (!msg) {
		msg = lua_pushfstring(L, "(error object is a %s value)", luaL_typename(L, 1));
	}
	luaL_traceback(L, L, msg, 1);
	return 1;
}

} // namespace

AddonSandbox::AddonSandbox(std::string name, std::string folder, SandboxLimits limits)
	: name_(std::move(name)), folder_(std::move(folder)), limits_(limits)
{
	L_ = lua_newstate(&AddonSandbox::Alloc, this, static_cast<unsigned>(std::rand()));
	if (!L_) {
		return;
	}
	OpenLibraries();
	limited_ = true;
}

AddonSandbox::~AddonSandbox()
{
	if (L_) {
		limited_ = false;
		lua_close(L_);
	}
}

AddonSandbox* AddonSandbox::Of(lua_State* L)
{
	void* ud = nullptr;
	if (lua_getallocf(L, &ud) != &AddonSandbox::Alloc) {
		return nullptr;
	}
	return static_cast<AddonSandbox*>(ud);
}

void* AddonSandbox::Alloc(void* ud, void* ptr, std::size_t old_size, std::size_t new_size)
{
	auto* s          = static_cast<AddonSandbox*>(ud);
	std::size_t old  = ptr ? old_size : 0;
	if (new_size == 0) {
		std::free(ptr);
		s->memory_ -= old;
		return nullptr;
	}
	if (s->limited_ && new_size > old && s->memory_ + (new_size - old) > s->limits_.memory_bytes) {
		s->alloc_failed_ = true;
		return nullptr;
	}
	void* p = std::realloc(ptr, new_size);
	if (p) {
		s->memory_ = s->memory_ - old + new_size;
	}
	return p;
}

void AddonSandbox::CheckTime(lua_State* L)
{
	if (depth_ == 0) {
		return; // loading or between calls: no deadline
	}
	if (!runaway_ && std::chrono::steady_clock::now() < deadline_) {
		return;
	}
	runaway_ = true; // sticky until the outermost call returns
	luaL_error(L, "add-on %s ran longer than %d ms", name_.c_str(), limits_.call_ms);
}

void AddonSandbox::Hook(lua_State* L, lua_Debug*)
{
	if (auto* s = Of(L)) {
		s->CheckTime(L);
	}
}

int AddonSandbox::MatchCheck(lua_State* L)
{
	if (auto* s = Of(L)) {
		s->CheckTime(L);
	}
	return 0;
}

int AddonSandbox::Print(lua_State* L)
{
	auto* s = Of(L);
	std::string line;
	int n = lua_gettop(L);
	for (int i = 1; i <= n; ++i) {
		size_t len   = 0;
		const char* t = luaL_tolstring(L, i, &len);
		if (i > 1) line += '\t';
		line.append(t, len);
		lua_pop(L, 1);
	}
	if (s && s->print_) {
		s->print_(line);
	}
	return 0;
}

// load(chunk [, chunkname [, mode [, env]]]): text only, whatever mode asks.
int AddonSandbox::Load(lua_State* L)
{
	int top = lua_gettop(L);
	if (top >= 3) {
		lua_pushliteral(L, "t");
		lua_replace(L, 3);
	} else {
		lua_settop(L, 2);
		lua_pushliteral(L, "t");
	}
	lua_pushvalue(L, lua_upvalueindex(1)); // the original load
	lua_insert(L, 1);
	lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
	return lua_gettop(L);
}

int AddonSandbox::CollectGarbage(lua_State* L)
{
	const char* opt = luaL_optstring(L, 1, "collect");
	if (std::strcmp(opt, "collect") && std::strcmp(opt, "count") && std::strcmp(opt, "step") &&
	    std::strcmp(opt, "isrunning")) {
		return luaL_error(L, "collectgarbage(\"%s\") is not available to add-ons", opt);
	}
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_insert(L, 1);
	lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
	return lua_gettop(L);
}

bool AddonSandbox::ReadFile(const std::string& relative, std::string& out, std::string* error) const
{
	if (!relative_path_ok(relative)) {
		if (error) *error = "'" + relative + "' is not a file name of the add-on's folder";
		return false;
	}
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path base = fs::weakly_canonical(fs::path(folder_), ec);
	if (ec || base.empty()) {
		if (error) *error = "cannot resolve the add-on's folder";
		return false;
	}
	fs::path path = fs::weakly_canonical(base / relative, ec);
	// A link that leads out of the folder is not the add-on's.
	auto b = base.native(), p = path.native();
	if (ec || p.size() <= b.size() || p.compare(0, b.size(), b) != 0 || p[b.size()] != fs::path::preferred_separator) {
		if (error) *error = "'" + relative + "' is not in the add-on's folder";
		return false;
	}
	if (!fs::is_regular_file(path, ec)) {
		if (error) *error = "no file " + relative;
		return false;
	}
	auto size = fs::file_size(path, ec);
	if (ec || size > kMaxFile) {
		if (error) *error = relative + " is larger than an add-on's file may be";
		return false;
	}
	std::ifstream in(path, std::ios::binary);
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return true;
}

// require(name): name.lua or a/b.lua for "a.b", in the add-on's folder, run once.
int AddonSandbox::Require(lua_State* L)
{
	auto* s          = Of(L);
	const char* name = luaL_checkstring(L, 1);
	if (!s || !module_name_ok(name)) {
		return luaL_error(L, "require: '%s' is not a module name (letters, digits, '_', parts joined by '.')", name);
	}
	lua_getfield(L, LUA_REGISTRYINDEX, kLoadedKey);
	lua_getfield(L, -1, name);
	if (lua_toboolean(L, -1)) {
		if (lua_islightuserdata(L, -1)) {
			return luaL_error(L, "require: '%s' requires itself", name);
		}
		return 1;
	}
	lua_pop(L, 1);
	std::string relative = name;
	for (auto& c : relative) {
		if (c == '.') c = '/';
	}
	relative += ".lua";
	std::string code, error;
	if (!s->ReadFile(relative, code, &error)) {
		return luaL_error(L, "require: %s", error.c_str());
	}
	std::string chunk = "@" + s->name_ + "/" + relative;
	if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK) {
		return lua_error(L);
	}
	lua_pushlightuserdata(L, s); // loading
	lua_setfield(L, -3, name);
	lua_pushstring(L, name);
	lua_call(L, 1, 1);
	if (lua_isnil(L, -1)) {
		lua_pop(L, 1);
		lua_pushboolean(L, 1);
	}
	lua_pushvalue(L, -1);
	lua_setfield(L, -3, name);
	return 1;
}

void AddonSandbox::OpenLibraries()
{
	lua_State* L = L_;
	luaL_openselectedlibs(L, LUA_GLIBK | LUA_COLIBK | LUA_MATHLIBK | LUA_STRLIBK | LUA_TABLIBK | LUA_UTF8LIBK, 0);

	lua_pushnil(L);
	lua_setglobal(L, "dofile");
	lua_pushnil(L);
	lua_setglobal(L, "loadfile");

	lua_getglobal(L, "load");
	lua_pushcclosure(L, &AddonSandbox::Load, 1);
	lua_setglobal(L, "load");

	lua_getglobal(L, "collectgarbage");
	lua_pushcclosure(L, &AddonSandbox::CollectGarbage, 1);
	lua_setglobal(L, "collectgarbage");

	lua_pushcfunction(L, &AddonSandbox::Print);
	lua_setglobal(L, "print");

	lua_getglobal(L, "string");
	lua_pushnil(L);
	lua_setfield(L, -2, "dump"); // binary chunks are not loaded, and are not made either
	lua_pop(L, 1);

	lua_newtable(L);
	lua_setfield(L, LUA_REGISTRYINDEX, kLoadedKey);
	lua_pushcfunction(L, &AddonSandbox::Require);
	lua_setglobal(L, "require");

	lua_pushcfunction(L, &AddonSandbox::MatchCheck);
	lua_setfield(L, LUA_REGISTRYINDEX, kMatchCheckKey);
	lua_sethook(L, &AddonSandbox::Hook, LUA_MASKCOUNT, kHookCount);
}

bool AddonSandbox::RunString(std::string_view code, std::string_view chunk_name, int nresults, std::string* error)
{
	std::string chunk(chunk_name);
	if (luaL_loadbufferx(L_, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK) {
		if (error) *error = lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "the chunk does not load";
		lua_pop(L_, 1);
		return false;
	}
	return Call(0, nresults, error);
}

bool AddonSandbox::RunFile(const std::string& relative, int nresults, std::string* error)
{
	std::string code;
	if (!ReadFile(relative, code, error)) {
		return false;
	}
	return RunString(code, "@" + name_ + "/" + relative, nresults, error);
}

bool AddonSandbox::Call(int nargs, int nresults, std::string* error)
{
	if (!fatal_.empty()) {
		lua_pop(L_, nargs + 1);
		if (error) *error = fatal_;
		return false;
	}
	int base = lua_gettop(L_) - nargs; // the function's index
	lua_pushcfunction(L_, traceback);
	lua_insert(L_, base);
	if (depth_++ == 0) {
		runaway_       = false;
		alloc_failed_  = false;
		deadline_      = std::chrono::steady_clock::now() + std::chrono::milliseconds(limits_.call_ms);
	}
	++t_sandbox_calls; // S5-19: the next copy frame gathers the add-ons again
	int status = hs_lua_pcall(L_, nargs, nresults, base);
	--depth_;
	lua_remove(L_, base);
	if (depth_ == 0) {
		if (runaway_) {
			fatal_ = "ran longer than " + std::to_string(limits_.call_ms) + " ms";
			// world-ha.md 6.3 (W5-5b): what the call wrote before it was stopped is rolled back with its unit
			hs::db::FailCurrentUnit("add-on " + name_ + " " + fatal_);
		} else if (alloc_failed_ || status == LUA_ERRMEM) {
			fatal_ = "reached its memory limit (" + std::to_string(limits_.memory_bytes >> 20) + " MiB)";
		}
	}
	if (status != LUA_OK) {
		if (error) {
			const char* msg = lua_tostring(L_, -1);
			*error = msg ? msg : "error";
		}
		lua_pop(L_, 1);
		return false;
	}
	if (!fatal_.empty()) { // a pcall inside caught it: the add-on stops all the same
		if (nresults > 0) lua_pop(L_, nresults);
		if (error) *error = fatal_;
		return false;
	}
	return true;
}

// The serialized form: a tag byte each, then the value.
//   n nil   t true   f false   i int64   d double   s u32 length + bytes   T u32 pairs + key, value ...
namespace {

void put_u32(std::string& out, std::uint32_t v)
{
	for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

void put_u64(std::string& out, std::uint64_t v)
{
	for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

struct Writer {
	lua_State* L;
	std::string& out;
	std::string* error;
	std::size_t max_bytes;
	std::set<const void*> seen;

	bool fail(const std::string& why)
	{
		if (error) *error = why;
		return false;
	}

	bool key_text(int index, std::string& text)
	{
		if (lua_type(L, index) == LUA_TSTRING) {
			text = lua_tostring(L, index);
		} else if (lua_type(L, index) == LUA_TNUMBER) {
			lua_pushvalue(L, index);
			text = "[" + std::string(lua_tostring(L, -1)) + "]";
			lua_pop(L, 1);
		} else {
			text = "[?]";
		}
		return true;
	}

	bool value(int index, const std::string& path, int depth)
	{
		index = lua_absindex(L, index);
		if (out.size() > max_bytes) return fail(path + " is larger than saved data may be");
		switch (lua_type(L, index)) {
			case LUA_TNIL: out.push_back('n'); return true;
			case LUA_TBOOLEAN: out.push_back(lua_toboolean(L, index) ? 't' : 'f'); return true;
			case LUA_TNUMBER:
				if (lua_isinteger(L, index)) {
					out.push_back('i');
					put_u64(out, static_cast<std::uint64_t>(lua_tointeger(L, index)));
				} else {
					double d = lua_tonumber(L, index);
					std::uint64_t bits;
					std::memcpy(&bits, &d, sizeof(bits));
					out.push_back('d');
					put_u64(out, bits);
				}
				return true;
			case LUA_TSTRING: {
				size_t len   = 0;
				const char* s = lua_tolstring(L, index, &len);
				out.push_back('s');
				put_u32(out, static_cast<std::uint32_t>(len));
				out.append(s, len);
				return true;
			}
			case LUA_TTABLE: {
				if (depth > 64) return fail(path + " nests tables too deep");
				const void* p = lua_topointer(L, index);
				if (!seen.insert(p).second) return fail(path + " holds a table it holds elsewhere too, which cannot be saved");
				if (lua_getmetatable(L, index)) {
					lua_pop(L, 1);
					return fail(path + " has a metatable, which cannot be saved");
				}
				out.push_back('T');
				std::size_t count_at = out.size();
				put_u32(out, 0);
				std::uint32_t count = 0;
				lua_pushnil(L);
				while (lua_next(L, index)) {
					int kt = lua_type(L, -2);
					std::string key;
					key_text(-2, key);
					std::string child = path + (lua_type(L, -2) == LUA_TSTRING ? "." + key : key);
					if (kt != LUA_TSTRING && kt != LUA_TNUMBER && kt != LUA_TBOOLEAN) {
						lua_pop(L, 2);
						return fail(path + " has a key of type " + lua_typename(L, kt) + ", which cannot be saved");
					}
					if (!value(-2, child, depth + 1) || !value(-1, child, depth + 1)) {
						lua_pop(L, 2);
						return false;
					}
					++count;
					lua_pop(L, 1);
				}
				for (int i = 0; i < 4; ++i) out[count_at + i] = static_cast<char>((count >> (8 * i)) & 0xff);
				return true;
			}
			default:
				return fail(path + " is a " + std::string(luaL_typename(L, index)) + ", which cannot be saved");
		}
	}
};

struct Reader {
	lua_State* L;
	std::string_view data;
	std::size_t at = 0;

	bool get_u32(std::uint32_t& v)
	{
		if (data.size() - at < 4) return false;
		v = 0;
		for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + i])) << (8 * i);
		at += 4;
		return true;
	}

	bool get_u64(std::uint64_t& v)
	{
		if (data.size() - at < 8) return false;
		v = 0;
		for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(static_cast<unsigned char>(data[at + i])) << (8 * i);
		at += 8;
		return true;
	}

	bool value(int depth)
	{
		if (at >= data.size() || depth > 66 || !lua_checkstack(L, 4)) return false;
		char tag = data[at++];
		switch (tag) {
			case 'n': lua_pushnil(L); return true;
			case 't': lua_pushboolean(L, 1); return true;
			case 'f': lua_pushboolean(L, 0); return true;
			case 'i': {
				std::uint64_t v;
				if (!get_u64(v)) return false;
				lua_pushinteger(L, static_cast<lua_Integer>(v));
				return true;
			}
			case 'd': {
				std::uint64_t v;
				if (!get_u64(v)) return false;
				double d;
				std::memcpy(&d, &v, sizeof(d));
				lua_pushnumber(L, d);
				return true;
			}
			case 's': {
				std::uint32_t len;
				if (!get_u32(len) || data.size() - at < len) return false;
				lua_pushlstring(L, data.data() + at, len);
				at += len;
				return true;
			}
			case 'T': {
				std::uint32_t count;
				if (!get_u32(count)) return false;
				lua_createtable(L, 0, static_cast<int>(std::min<std::uint32_t>(count, 1024)));
				for (std::uint32_t i = 0; i < count; ++i) {
					if (!value(depth + 1)) return false;
					if (lua_isnil(L, -1) || (lua_type(L, -1) == LUA_TNUMBER && std::isnan(lua_tonumber(L, -1)))) return false;
					if (!value(depth + 1)) return false;
					lua_rawset(L, -3);
				}
				return true;
			}
			default:
				return false;
		}
	}
};

} // namespace

bool SerializeValue(lua_State* L, int index, std::string& out, std::string* error, std::string_view what,
                    std::size_t max_bytes)
{
	out.clear();
	Writer w{L, out, error, max_bytes, {}};
	if (!lua_checkstack(L, 200)) {
		if (error) *error = "no stack";
		return false;
	}
	return w.value(index, std::string(what), 0);
}

bool DeserializeValue(lua_State* L, std::string_view data, std::string* error)
{
	int top = lua_gettop(L);
	Reader r{L, data};
	if (!r.value(0) || r.at != data.size()) {
		lua_settop(L, top);
		if (error) *error = "the saved data does not read";
		return false;
	}
	return true;
}

} // namespace hs
