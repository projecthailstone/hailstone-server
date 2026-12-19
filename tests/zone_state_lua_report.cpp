// The S5-8 refusal report, load-time part (docs/server/zone-state.md 3.9, 15, 16.7; question 4.14).
//
//   zone_state_lua_report <quests folder> [out.tsv]
//   zone_state_lua_report --encounters <quests folder> [out.tsv]
//
// Loads every quest script of the folder the way LuaParser::LoadScript does (its own environment over _G, the
// folder's lua_modules on the require path), one Lua state for all of them as one zone has, then captures each with
// the zone's capture code (zone/zone_state_lua_capture.h) and counts what it refuses, by cause. The quest API is not
// here: every global the state does not have is a stub (a table whose every field and call is the stub again, kept in
// _G so the capture writes it by name), and a script whose load fails even so is counted apart. Runtime values (what
// handlers assign later) are not seen here; utils/zone_state/lua_refusal_report.py adds a static scan for those and
// merges both into the report.
//
// One line per script in out.tsv: path, status (carried, refused, load-error), entries, causes (cause:count,...),
// first refused value or the load error.
//
// --encounters (S5-9): every encounter script (<zone>/encounters/*.lua, as package encounter_<name>) is loaded the
// same way and its event_encounter_load run with eq.register_*_event recording what it registers; each registered
// function is then named as the zone state names it (LuaCapture::NameFunction). A registration whose function has no
// name (a function made at runtime, such as an inline function(e) ... end) cannot be carried: those are the encounter
// files to rewrite. Registrations made later, inside handlers, are not seen. One line per registration in out.tsv:
// path, event registered on, function name or "refused:<cause>".

#include "common/zone_state/lua_records.h"
#include "zone/zone_state_lua_capture.h"

#include "lua.hpp"

#include "hs_perl_lua.h"       // the zone's built-in modules (zone/lua/*.lua), as the zone preloads them
#include "hs_quest_data_lua.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace zs = hs::zone_state;

namespace {

const char *kStub = R"lua(
local stub = {}
local mt = {}
local function self() return stub end
mt.__index = self
mt.__call = self
mt.__add = self; mt.__sub = self; mt.__mul = self; mt.__div = self; mt.__mod = self; mt.__unm = self
mt.__idiv = self; mt.__pow = self; mt.__concat = function() return "stub" end
mt.__band = self; mt.__bor = self; mt.__bxor = self; mt.__shl = self; mt.__shr = self; mt.__bnot = self
mt.__len = function() return 0 end
mt.__lt = function() return false end
mt.__le = function() return false end
mt.__tostring = function() return "stub" end
setmetatable(stub, mt)
rawset(_G, "__quest_api_stub", stub)
setmetatable(_G, {__index = function(t, k) return stub end})
)lua";

int LoadHsPerl(lua_State *L)
{
	if (luaL_loadbuffer(L, kHsPerlLua, sizeof(kHsPerlLua) - 1, "=hs_perl") != LUA_OK) {
		return lua_error(L);
	}
	lua_call(L, 0, 1);
	return 1;
}

int LoadHsQuestData(lua_State *L)
{
	if (luaL_loadbuffer(L, kHsQuestDataLua, sizeof(kHsQuestDataLua) - 1, "=hs_quest_data") != LUA_OK) {
		return lua_error(L);
	}
	lua_call(L, 0, 1);
	return 1;
}

void Hook(lua_State *L, lua_Debug *)
{
	luaL_error(L, "the load ran too long");
}

bool LoadPackage(lua_State *L, const std::string &package, const std::string &file, std::string &error)
{
	std::ifstream f(file, std::ios::binary);
	std::ostringstream ss;
	ss << f.rdbuf();
	std::string body = ss.str();
	if (body.compare(0, 3, "\xEF\xBB\xBF") == 0) {
		body.erase(0, 3);
	}
	if (!body.empty() && body[0] == '#') {
		body.replace(0, 1, "--");
	}
	const int top = lua_gettop(L);
	if (luaL_loadbuffer(L, body.data(), body.size(), ("@" + file).c_str()) != LUA_OK) {
		error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load error";
		lua_settop(L, top);
		return false;
	}
	lua_createtable(L, 0, 0);
	lua_getglobal(L, "_G");
	lua_setfield(L, -2, "__index");
	lua_pushvalue(L, -1);
	lua_setmetatable(L, -2);
	lua_pushvalue(L, -1);
	lua_setfield(L, LUA_REGISTRYINDEX, package.c_str());
	lua_setupvalue(L, -2, 1);
	lua_sethook(L, Hook, LUA_MASKCOUNT, 50000000);
	const int rc = lua_pcall(L, 0, 0, 0);
	lua_sethook(L, nullptr, 0, 0);
	if (rc != LUA_OK) {
		error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "run error";
		lua_settop(L, top);
		return false;
	}
	lua_settop(L, top);
	zs::LuaTakeBaseline(L, package);
	return true;
}

std::string OneLine(std::string s)
{
	std::replace(s.begin(), s.end(), '\t', ' ');
	std::replace(s.begin(), s.end(), '\n', ' ');
	return s;
}

const char *kRecorder = R"lua(
local rec = {}
debug.getregistry().__hs_registrations = rec
local eqt = setmetatable({}, {__index = function() return __quest_api_stub end})
local function record(kind)
	return function(...)
		local n = select('#', ...)
		rec[#rec + 1] = {kind = kind, fn = (select(n, ...)), id = n >= 3 and tostring((select(n - 1, ...))) or ""}
	end
end
eqt.register_npc_event = record("npc")
eqt.register_player_event = record("player")
eqt.register_item_event = record("item")
eqt.register_spell_event = record("spell")
rawset(_G, "eq", eqt)
)lua";

// The --encounters report.
int Encounters(const fs::path &root, const char *out_tsv, lua_State *L)
{
	if (luaL_dostring(L, kRecorder) != LUA_OK) {
		std::cerr << "recorder: " << lua_tostring(L, -1) << "\n";
		return 1;
	}
	std::vector<std::string> files;
	for (const auto &zone : fs::directory_iterator(root)) {
		const fs::path dir = zone.path() / "encounters";
		if (!fs::is_directory(dir)) {
			continue;
		}
		for (const auto &f : fs::recursive_directory_iterator(dir)) {
			if (f.is_regular_file() && f.path().extension() == ".lua") {
				files.push_back(fs::relative(f.path(), root).generic_string());
			}
		}
	}
	std::sort(files.begin(), files.end());
	std::ofstream tsv;
	if (out_tsv) {
		tsv.open(out_tsv);
	}
	zs::LuaObjectHooks hooks;
	size_t load_errors = 0, run_errors = 0, registrations = 0, named = 0, not_function = 0;
	std::map<std::string, size_t> refused_files; // path -> refused registrations
	std::map<std::string, size_t> causes;
	for (const auto &rel : files) {
		const std::string name    = fs::path(rel).stem().string();
		const std::string package = "encounter_" + name;
		std::string error;
		lua_getfield(L, LUA_REGISTRYINDEX, "__hs_registrations");
		const int rec = lua_gettop(L);
		for (lua_Integer i = static_cast<lua_Integer>(lua_rawlen(L, rec)); i >= 1; --i) {
			lua_pushnil(L);
			lua_rawseti(L, rec, i);
		}
		if (!LoadPackage(L, package, (root / rel).string(), error)) {
			++load_errors;
			if (tsv) {
				tsv << rel << "\tload-error\t" << OneLine(error) << "\n";
			}
			lua_settop(L, rec - 1);
			continue;
		}
		lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
		lua_getfield(L, -1, "event_encounter_load");
		lua_remove(L, -2);
		if (lua_isfunction(L, -1)) {
			lua_getglobal(L, "__quest_api_stub");
			lua_sethook(L, Hook, LUA_MASKCOUNT, 50000000);
			if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
				++run_errors;
				if (tsv) {
					tsv << rel << "\trun-error\t" << OneLine(lua_tostring(L, -1) ? lua_tostring(L, -1) : "?") << "\n";
				}
				lua_pop(L, 1);
			}
			lua_sethook(L, nullptr, 0, 0);
		} else {
			lua_pop(L, 1);
		}
		zs::LuaCapture cap(L, hooks);
		const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, rec));
		for (lua_Integer i = 1; i <= n; ++i) {
			lua_rawgeti(L, rec, i);
			lua_getfield(L, -1, "kind");
			lua_getfield(L, -2, "id");
			const std::string on = std::string(lua_tostring(L, -2)) + " " + (lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
			lua_pop(L, 2);
			lua_getfield(L, -1, "fn");
			if (!lua_isfunction(L, -1)) {
				++not_function; // the zone ignores these too (register_*_event checks the type)
				lua_pop(L, 2);
				continue;
			}
			++registrations;
			std::string fn, cause;
			if (cap.NameFunction(package, -1, fn, cause)) {
				++named;
				if (tsv) {
					tsv << rel << "\t" << on << "\t" << zs::DescribeLuaValue(fn) << "\n";
				}
			} else {
				++refused_files[rel];
				++causes[cause];
				if (tsv) {
					lua_Debug ar;
					lua_pushvalue(L, -1);
					lua_getinfo(L, ">S", &ar);
					tsv << rel << "\t" << on << "\trefused:" << cause << " (defined at line " << ar.linedefined << ")\n";
				}
			}
			lua_pop(L, 2);
		}
		lua_settop(L, rec - 1);
	}
	size_t refused = 0;
	for (const auto &[f, k] : refused_files) {
		refused += k;
	}
	std::cout << "encounter files " << files.size() << " load errors " << load_errors << " run errors " << run_errors
		<< "\n";
	std::cout << "registrations " << registrations << " named " << named << " refused " << refused << " in "
		<< refused_files.size() << " file(s); " << not_function << " registered a non-function (ignored)\n";
	for (const auto &[c, k] : causes) {
		std::cout << "cause " << c << ": " << k << "\n";
	}
	for (const auto &[f, k] : refused_files) {
		std::cout << "refused " << f << ": " << k << "\n";
	}
	return 0;
}

} // namespace

int main(int argc, char **argv)
{
	const bool encounters = argc > 1 && std::string(argv[1]) == "--encounters";
	if (encounters) {
		--argc;
		++argv;
	}
	if (argc < 2) {
		std::cerr << "usage: zone_state_lua_report [--encounters] <quests folder> [out.tsv]\n";
		return 2;
	}
	const fs::path root = argv[1];
	std::vector<std::string> files;
	for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
		const auto rel = fs::relative(it->path(), root).generic_string();
		if (it->is_directory() && (rel == "lua_modules" || rel == "plugins" || rel.rfind(".", 0) == 0)) {
			it.disable_recursion_pending();
			continue;
		}
		if (!it->is_regular_file() || it->path().extension() != ".lua") {
			continue;
		}
		const auto name = it->path().filename().string();
		if (name.rfind("script_init", 0) == 0) {
			continue; // runs in _G, not as a script with state of its own
		}
		files.push_back(rel);
	}
	std::sort(files.begin(), files.end());

	lua_State *L = luaL_newstate();
	luaL_openlibs(L);
	if (luaL_dostring(L, kStub) != LUA_OK) {
		std::cerr << "stub: " << lua_tostring(L, -1) << "\n";
		return 1;
	}
	lua_getglobal(L, "package");
	const std::string modules = (root / "lua_modules").string();
	lua_pushstring(L, (modules + "/?.lua;" + modules + "/?/init.lua;" + (root / "plugins").string() + "/?.lua").c_str());
	lua_setfield(L, -2, "path");
	lua_getfield(L, -1, "preload");
	lua_pushcfunction(L, LoadHsPerl);
	lua_setfield(L, -2, "hs_perl");
	lua_pushcfunction(L, LoadHsQuestData);
	lua_setfield(L, -2, "hs_quest_data");
	lua_pop(L, 2);

	if (encounters) {
		const int rc = Encounters(root, argc > 2 ? argv[2] : nullptr, L);
		lua_close(L);
		return rc;
	}

	std::ofstream tsv;
	if (argc > 2) {
		tsv.open(argv[2]);
	}
	zs::LuaRefusalReport report;
	size_t load_errors = 0;
	zs::LuaObjectHooks hooks; // no quest objects at load time: every userdata is reported by its metatable name
	hooks.to_ref = [](lua_State *L, int index, zs::LuaObjectRef &, std::string &what) {
		what = "userdata";
		if (luaL_getmetafield(L, index, "__name") != LUA_TNIL) {
			what = lua_tostring(L, -1) ? lua_tostring(L, -1) : "userdata";
			lua_pop(L, 1);
		}
		return false;
	};
	for (const auto &rel : files) {
		const std::string package = "q:" + rel;
		std::string error;
		if (!LoadPackage(L, package, (root / rel).string(), error)) {
			++load_errors;
			if (tsv) {
				tsv << rel << "\tload-error\t0\t\t" << OneLine(error) << "\n";
			}
			continue;
		}
		zs::LuaScriptRecord r;
		r.package = package;
		{
			zs::LuaCapture cap(L, hooks);
			cap.Capture(package, r);
		}
		report.Add(r);
		if (tsv) {
			std::map<std::string, size_t> causes;
			for (const auto &x : r.refused) {
				++causes[x.cause];
			}
			std::string c;
			for (const auto &[k, n] : causes) {
				c += (c.empty() ? "" : ",") + k + ":" + std::to_string(n);
			}
			tsv << rel << "\t" << (r.refused.empty() ? "carried" : "refused") << "\t" << r.entries.size() << "\t" << c
				<< "\t" << (r.refused.empty() ? "" : OneLine(r.refused.front().where)) << "\n";
		}
	}
	std::cout << "files " << files.size() << " load errors " << load_errors << "\n";
	for (const auto &l : report.Lines()) {
		std::cout << l << "\n";
	}
	lua_close(L);
	return 0;
}
