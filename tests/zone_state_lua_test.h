#pragma once

// Lua upvalue capture (zone/zone_state_lua_capture.h, common/zone_state/lua_records.h; docs/server/zone-state.md
// 3.9; slice S5-8). Scripts are loaded the way LuaParser::LoadScript loads them (an environment table per package,
// registry[package], over _G), changed by calling their handlers, captured, written into a state blob and read back,
// then put into a second Lua state that loaded the same scripts, where the handlers see the same state: numbers,
// strings, nested and shared tables, a cycle, quest objects (a fake mob class through the hooks), the script's own
// functions, modules and their class instances. A value that cannot be carried (a function made at runtime, a
// coroutine, an item) refuses the script, with its cause. Then the load decision (checksum), malformed records, and
// the refusal report.

#include "common/zone_state/format.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"
#include "zone/zone_state_lua_capture.h"

#include "lua.hpp"

#include <cstring>
#include <map>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zs_lua_test {

namespace zs = hs::zone_state;

// The script most tests use: file-level locals of each kind, a global, a helper, a dispatch table of the script's
// own functions, and a dump of everything.
inline const char *kStateScript = R"lua(
local counter = 0
local name = "x"
local list = {}
local index = {}
local ring = {}
ring.self = ring
local target = nil
local nested = {a = {b = {c = "deep"}}}
pi = 3.5
local function helper(n) counter = counter + n end
local handlers = { add = function(n) helper(n) end }
function event_add(n) handlers.add(n) end
function event_name(s) name = s end
function event_push(key) local e = {key = key, n = #list + 1}; table.insert(list, e); index[key] = e end
function event_target(m) target = m end
function event_global() made_later = {1, 2, [true] = "yes", [2.5] = "f"} end
function event_nested(v) nested.a.b.c = v; nested.a.again = nested.a end
function dump()
	local parts = {tostring(counter), name, tostring(pi), tostring(#list)}
	for i, e in ipairs(list) do parts[#parts + 1] = e.key .. "=" .. tostring(index[e.key] == e) .. e.n end
	parts[#parts + 1] = tostring(ring.self == ring)
	parts[#parts + 1] = target and ("mob" .. tostring(uid_of(target))) or "nil"
	if made_later then parts[#parts + 1] = tostring(made_later[true]) .. tostring(made_later[2.5]) .. #made_later end
	parts[#parts + 1] = nested.a.b.c .. tostring(nested.a.again == nested.a)
	return table.concat(parts, ",")
end
)lua";

inline const char *kRefusingScript = R"lua(
local cb = nil
local co = nil
local ok = 1
function event_closure() cb = function() return 1 end end
function event_co() co = coroutine.create(function() end) end
function event_item(i) held = i end
function event_ok(v) ok = v end
function dump() return tostring(ok) .. tostring(cb ~= nil) .. tostring(held ~= nil) end
)lua";

inline const char *kModuleScript = R"lua(
local box = require("box")
local b = box.new(1)
local floor = math.floor
local m = math
function event_set(v) b = box.new(v) end
function dump() return tostring(b:get()) .. "," .. tostring(floor(2.5)) .. "," .. tostring(m == math) end
)lua";

// Entities "here": uid -> alive. A fake quest object is a "TestMob" userdata holding its uid.
struct World {
	std::set<uint64> live;
};

inline int UidOf(lua_State *L)
{
	auto *p = static_cast<uint64 *>(luaL_checkudata(L, 1, "TestMob"));
	lua_pushinteger(L, static_cast<lua_Integer>(*p));
	return 1;
}

inline void PushMob(lua_State *L, uint64 uid)
{
	auto *p = static_cast<uint64 *>(lua_newuserdatauv(L, sizeof(uint64), 0));
	*p = uid;
	luaL_setmetatable(L, "TestMob");
}

inline void PushItem(lua_State *L)
{
	lua_newuserdatauv(L, 8, 0);
	luaL_setmetatable(L, "TestItem");
}

inline zs::LuaObjectHooks Hooks(World *w)
{
	zs::LuaObjectHooks h;
	h.to_ref = [](lua_State *L, int index, zs::LuaObjectRef &out, std::string &what) -> bool {
		if (auto *p = static_cast<uint64 *>(luaL_testudata(L, index, "TestMob"))) {
			out.cls       = zs::LuaObjectClass::kNpc;
			out.uid       = *p;
			out.entity_id = static_cast<uint16>(*p & 0xffff);
			return true;
		}
		what = "TestItem";
		return false;
	};
	h.push = [w](lua_State *L, const zs::LuaObjectRef &r) -> bool {
		if (!w->live.count(r.uid)) {
			lua_pushnil(L);
			return false;
		}
		PushMob(L, r.uid);
		return true;
	};
	return h;
}

inline lua_State *NewState()
{
	lua_State *L = luaL_newstate();
	luaL_openlibs(L);
	luaL_newmetatable(L, "TestMob");
	lua_pop(L, 1);
	luaL_newmetatable(L, "TestItem");
	lua_pop(L, 1);
	lua_register(L, "uid_of", UidOf);
	// a module with a class, as lua_modules/aa_box.lua
	luaL_dostring(L, "local box = {}; box.__index = box; function box.new(v) return setmetatable({v = v}, box) end; "
		"function box:get() return self.v end; package.loaded['box'] = box");
	return L;
}

// LuaParser::LoadScript's environment, then the baseline.
inline bool LoadBytes(lua_State *L, const std::string &package, std::string_view source)
{
	if (luaL_loadbuffer(L, source.data(), source.size(), ("@" + package).c_str()) != LUA_OK) {
		lua_pop(L, 1);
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
	if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
		lua_pop(L, 1);
		return false;
	}
	zs::LuaTakeBaseline(L, package);
	return true;
}

inline bool Load(lua_State *L, const std::string &package, const char *source)
{
	return LoadBytes(L, package, source);
}

inline int DumpWriter(lua_State *, const void *p, size_t sz, void *ud)
{
	static_cast<std::string *>(ud)->append(static_cast<const char *>(p), sz);
	return 0;
}

// The source compiled and dumped without debug information (its upvalues have no names).
inline std::string Stripped(const char *source)
{
	lua_State *L = luaL_newstate();
	std::string out;
	if (luaL_loadbuffer(L, source, std::strlen(source), "=stripped") == LUA_OK) {
		lua_dump(L, DumpWriter, &out, 1);
	}
	lua_close(L);
	return out;
}

// Globals of a script's environment, for the tests that look at one.
inline int EnvType(lua_State *L, const std::string &package, const char *name)
{
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	lua_pushstring(L, name);
	lua_rawget(L, -2);
	const int t = lua_type(L, -1);
	lua_pop(L, 2);
	return t;
}

// Calls env[fn](arg) where arg is pushed by `push` (nothing when null); returns the string result.
template <typename Push>
inline std::string Call(lua_State *L, const std::string &package, const char *fn, Push push)
{
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	lua_getfield(L, -1, fn);
	const int args = push(L);
	std::string out;
	if (lua_pcall(L, args, 1, 0) != LUA_OK) {
		out = std::string("error: ") + lua_tostring(L, -1);
	} else if (lua_isstring(L, -1)) {
		out = lua_tostring(L, -1);
	}
	lua_pop(L, 2);
	return out;
}

inline std::string Dump(lua_State *L, const std::string &package)
{
	return Call(L, package, "dump", [](lua_State *) { return 0; });
}

inline zs::LuaScriptRecord Capture(lua_State *L, World *w, const std::string &package, uint64 checksum = 7)
{
	zs::LuaScriptRecord r;
	r.package  = package;
	r.filename = "quests/zone/" + package + ".lua";
	r.checksum = checksum;
	zs::LuaCapture cap(L, Hooks(w));
	cap.Capture(package, r);
	return r;
}

inline std::string Blob(const zs::LuaState &s)
{
	zs::StateBuilder b;
	zs::AddLua(b, s);
	std::string error;
	return b.Finish(zs::Header{}, error);
}

} // namespace zs_lua_test

class ZoneStateLuaTest : public Test::Suite {
public:
	ZoneStateLuaTest()
	{
		TEST_ADD(ZoneStateLuaTest::RoundTripTest);
		TEST_ADD(ZoneStateLuaTest::SharedTablesAndCycleTest);
		TEST_ADD(ZoneStateLuaTest::DeterministicBytesTest);
		TEST_ADD(ZoneStateLuaTest::MobReferencesTest);
		TEST_ADD(ZoneStateLuaTest::ModulesAndClassesTest);
		TEST_ADD(ZoneStateLuaTest::UnchangedCodeNotWrittenTest);
		TEST_ADD(ZoneStateLuaTest::GlobalsRemovedTest);
		TEST_ADD(ZoneStateLuaTest::RefusedFunctionTest);
		TEST_ADD(ZoneStateLuaTest::RefusedCoroutineAndUserdataTest);
		TEST_ADD(ZoneStateLuaTest::ApplyIsAtomicTest);
		TEST_ADD(ZoneStateLuaTest::ChecksumResetsTest);
		TEST_ADD(ZoneStateLuaTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateLuaTest::UidsTest);
		TEST_ADD(ZoneStateLuaTest::ReportTest);
		TEST_ADD(ZoneStateLuaTest::SchemaTest);
		TEST_ADD(ZoneStateLuaTest::PathsDoNotCollideTest);
		TEST_ADD(ZoneStateLuaTest::AmbiguousPathRefusedTest);
		TEST_ADD(ZoneStateLuaTest::RemovedHandlerStaysRemovedTest);
		TEST_ADD(ZoneStateLuaTest::ModuleTablesSharedTest);
		TEST_ADD(ZoneStateLuaTest::KeepAndRestoreScriptTest);
	}

private:
	void RoundTripTest()
	{
		using namespace zs_lua_test;
		World w;
		w.live = {0x100000005ull};
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "npc_1", kStateScript));
		Call(a, "npc_1", "event_add", [](lua_State *L) { lua_pushinteger(L, 5); return 1; });
		Call(a, "npc_1", "event_add", [](lua_State *L) { lua_pushinteger(L, 2); return 1; });
		Call(a, "npc_1", "event_name", [](lua_State *L) { lua_pushstring(L, "na\0me"); return 1; });
		Call(a, "npc_1", "event_push", [](lua_State *L) { lua_pushstring(L, "k1"); return 1; });
		Call(a, "npc_1", "event_push", [](lua_State *L) { lua_pushstring(L, "k2"); return 1; });
		Call(a, "npc_1", "event_target", [](lua_State *L) { PushMob(L, 0x100000005ull); return 1; });
		Call(a, "npc_1", "event_global", [](lua_State *) { return 0; });
		Call(a, "npc_1", "event_nested", [](lua_State *L) { lua_pushstring(L, "changed"); return 1; });
		const std::string before = Dump(a, "npc_1");
		TEST_ASSERT_EQUALS(before, std::string("7,na,3.5,2,k1=true1,k2=true2,true,mob4294967301,yesf2,changedtrue"));

		zs::LuaState s;
		s.scripts["npc_1"] = Capture(a, &w, "npc_1");
		TEST_ASSERT(s.scripts["npc_1"].refused.empty());
		TEST_ASSERT(!s.scripts["npc_1"].entries.empty());

		// through a blob and back
		const std::string bytes = Blob(s);
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(bytes, blob, error));
		zs::LuaState read;
		std::vector<std::string> skipped;
		TEST_ASSERT(zs::ReadLua(blob, read, skipped, error));
		TEST_ASSERT(read == s);
		TEST_ASSERT_EQUALS(Blob(read), bytes);

		// into another state that loaded the same script
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "npc_1", kStateScript));
		TEST_ASSERT(Dump(b, "npc_1") != before);
		zs::LuaApplyStats stats;
		{
			zs::LuaCapture cap(b, Hooks(&w));
			TEST_ASSERT(cap.Apply(read.scripts["npc_1"], stats, error));
		}
		TEST_ASSERT_EQUALS(Dump(b, "npc_1"), before);
		TEST_ASSERT(stats.globals >= 2); // pi and made_later
		TEST_ASSERT(stats.upvalues >= 6);
		TEST_ASSERT_EQUALS(stats.objects_gone, (size_t) 0);
		// the handlers go on from there: the helper adds to the carried counter
		Call(b, "npc_1", "event_add", [](lua_State *L) { lua_pushinteger(L, 1); return 1; });
		TEST_ASSERT_EQUALS(Dump(b, "npc_1").substr(0, 2), std::string("8,"));
		Call(b, "npc_1", "event_add", [](lua_State *L) { lua_pushinteger(L, -1); return 1; });
		// a capture of the loaded state is the record it was loaded from
		TEST_ASSERT(Capture(b, &w, "npc_1") == s.scripts["npc_1"]);
		lua_close(a);
		lua_close(b);
	}

	void SharedTablesAndCycleTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		Call(a, "p", "event_push", [](lua_State *L) { lua_pushstring(L, "only"); return 1; });
		Call(a, "p", "event_nested", [](lua_State *L) { lua_pushstring(L, "v"); return 1; });
		const auto r = Capture(a, &w, "p");
		std::string error;
		size_t tables = 0;
		TEST_ASSERT(zs::CheckLuaValues(r, error, &tables));
		// list, index, the one entry they share, ring, nested and its two inner tables, handlers: each once
		TEST_ASSERT_EQUALS(tables, (size_t) 8);
		bool back_ref = false;
		const auto text = zs::DescribeLuaEntries(r);
		for (size_t i = 0; i < r.entries.size(); ++i) {
			const auto &e = r.entries[i];
			const std::string &d = text[i];
			TEST_ASSERT(!d.empty());
			if (e.name == "ring") {
				TEST_ASSERT(d.find("\"self\"=@") != std::string::npos); // the cycle
			}
			if (e.name == "index") {
				back_ref = d.find("\"only\"=@") != std::string::npos; // the entry the list wrote first
			}
		}
		TEST_ASSERT(back_ref);
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "p", kStateScript));
		zs::LuaApplyStats stats;
		std::optional<zs::LuaCapture> cap_holder;
		cap_holder.emplace(b, Hooks(&w));
		auto &cap = *cap_holder;
		TEST_ASSERT(cap.Apply(r, stats, error));
		TEST_ASSERT_EQUALS(Dump(b, "p"), Dump(a, "p"));
		TEST_ASSERT(Dump(b, "p").find("only=true1") != std::string::npos);
		lua_close(a);
		cap_holder.reset(); // its registry ref goes before the state closes
		lua_close(b);
	}

	void DeterministicBytesTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		Call(a, "p", "event_global", [](lua_State *) { return 0; });
		const auto r1 = Capture(a, &w, "p");
		const auto r2 = Capture(a, &w, "p");
		TEST_ASSERT(r1 == r2);
		// mixed keys come out in one order: booleans, numbers, strings
		for (const auto &e : r1.entries) {
			if (e.name == "made_later") {
				TEST_ASSERT_EQUALS(zs::DescribeLuaValue(e.value), std::string("#1{true=\"yes\",1=1,2=2,2.5=\"f\"}"));
			}
		}
		// another state with the same history writes the same bytes
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "p", kStateScript));
		Call(b, "p", "event_global", [](lua_State *) { return 0; });
		TEST_ASSERT(Capture(b, &w, "p") == r1);
		lua_close(a);
		lua_close(b);
	}

	void MobReferencesTest()
	{
		using namespace zs_lua_test;
		World w;
		w.live = {0x200000001ull};
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		Call(a, "p", "event_target", [](lua_State *L) { PushMob(L, 0x200000001ull); return 1; });
		const auto r = Capture(a, &w, "p");
		bool found = false;
		for (const auto &e : r.entries) {
			if (e.name == "target") {
				TEST_ASSERT_EQUALS(zs::DescribeLuaValue(e.value), std::string("<NPC 1 uid 0x200000001>"));
				found = true;
			}
		}
		TEST_ASSERT(found);
		std::string error;
		// the mob is here: the object for it
		{
			lua_State *b = NewState();
			TEST_ASSERT(Load(b, "p", kStateScript));
			zs::LuaApplyStats stats;
			std::optional<zs::LuaCapture> cap_holder;
			cap_holder.emplace(b, Hooks(&w));
			auto &cap = *cap_holder;
			TEST_ASSERT(cap.Apply(r, stats, error));
			TEST_ASSERT(Dump(b, "p").find("mob8589934593") != std::string::npos);
			TEST_ASSERT_EQUALS(stats.objects_gone, (size_t) 0);
			cap_holder.reset(); // its registry ref goes before the state closes
			lua_close(b);
		}
		// it is gone: nil
		{
			World empty;
			lua_State *b = NewState();
			TEST_ASSERT(Load(b, "p", kStateScript));
			Call(b, "p", "event_target", [](lua_State *L) { PushMob(L, 0x99ull); return 1; });
			zs::LuaApplyStats stats;
			std::optional<zs::LuaCapture> cap_holder;
			cap_holder.emplace(b, Hooks(&empty));
			auto &cap = *cap_holder;
			TEST_ASSERT(cap.Apply(r, stats, error));
			TEST_ASSERT(Dump(b, "p").find(",nil,") != std::string::npos);
			TEST_ASSERT_EQUALS(stats.objects_gone, (size_t) 1);
			cap_holder.reset(); // its registry ref goes before the state closes
			lua_close(b);
		}
		lua_close(a);
	}

	void ModulesAndClassesTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "m", kModuleScript));
		Call(a, "m", "event_set", [](lua_State *L) { lua_pushinteger(L, 42); return 1; });
		TEST_ASSERT_EQUALS(Dump(a, "m"), std::string("42,2,true"));
		const auto r = Capture(a, &w, "m");
		TEST_ASSERT(r.refused.empty());
		std::map<std::string, std::string> d;
		for (const auto &e : r.entries) {
			d[e.name] = zs::DescribeLuaValue(e.value);
		}
		TEST_ASSERT_EQUALS(d["box"], std::string("module:box"));
		TEST_ASSERT_EQUALS(d["m"], std::string("_G.math"));
		TEST_ASSERT_EQUALS(d["b"], std::string("#1{\"v\"=42} mt module:box"));
		TEST_ASSERT(d.count("floor") == 0); // math.floor as the load left it: code, not written
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "m", kModuleScript));
		zs::LuaApplyStats stats;
		std::string error;
		std::optional<zs::LuaCapture> cap_holder;
		cap_holder.emplace(b, Hooks(&w));
		auto &cap = *cap_holder;
		TEST_ASSERT(cap.Apply(r, stats, error));
		TEST_ASSERT_EQUALS(Dump(b, "m"), std::string("42,2,true")); // the instance has its class's methods
		lua_close(a);
		cap_holder.reset(); // its registry ref goes before the state closes
		lua_close(b);
	}

	void UnchangedCodeNotWrittenTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		const auto r = Capture(a, &w, "p");
		for (const auto &e : r.entries) {
			// the handlers, dump and the helper are code; _ENV is the script's environment
			TEST_ASSERT(e.name != "event_add" && e.name != "dump" && e.name != "helper" && e.name != "_ENV");
			TEST_ASSERT(e.name != "__index");
			if (e.name == "handlers") {
				// a dispatch table of the script's own (anonymous) function: written as its path, not refused
				TEST_ASSERT(zs::DescribeLuaValue(e.value).find("fn:g:event_add^handlers.add") != std::string::npos);
			}
		}
		lua_close(a);
	}

	void GlobalsRemovedTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		const auto r = Capture(a, &w, "p"); // made_later is not set
		Call(a, "p", "event_global", [](lua_State *) { return 0; });
		TEST_ASSERT(Dump(a, "p").find("yesf2") != std::string::npos);
		zs::LuaApplyStats stats;
		std::string error;
		std::optional<zs::LuaCapture> cap_holder;
		cap_holder.emplace(a, Hooks(&w));
		auto &cap = *cap_holder;
		TEST_ASSERT(cap.Apply(r, stats, error));
		TEST_ASSERT_EQUALS(stats.cleared, (size_t) 1);
		TEST_ASSERT(Dump(a, "p").find("yesf2") == std::string::npos);
		TEST_ASSERT(Capture(a, &w, "p") == r);
		cap_holder.reset(); // its registry ref goes before the state closes
		lua_close(a);
	}

	void RefusedFunctionTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "r", kRefusingScript));
		Call(a, "r", "event_ok", [](lua_State *L) { lua_pushinteger(L, 9); return 1; });
		TEST_ASSERT(Capture(a, &w, "r").refused.empty());
		Call(a, "r", "event_closure", [](lua_State *) { return 0; });
		const auto r = Capture(a, &w, "r");
		TEST_ASSERT(r.entries.empty()); // nothing is carried
		TEST_ASSERT_EQUALS(r.refused.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(r.refused[0].cause, std::string("function"));
		TEST_ASSERT_EQUALS(r.refused[0].where, std::string("upvalue g:dump^cb")); // dump names cb first
		// the record survives a blob, and a load resets the script
		zs::LuaState s;
		s.scripts["r"] = r;
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(Blob(s), blob, error));
		zs::LuaState read;
		std::vector<std::string> skipped;
		TEST_ASSERT(zs::ReadLua(blob, read, skipped, error));
		TEST_ASSERT(read == s);
		TEST_ASSERT(zs::DecideLuaLoad(7, read.scripts["r"]) == zs::LuaLoadAction::kResetRefused);
		lua_close(a);
	}

	void RefusedCoroutineAndUserdataTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "r", kRefusingScript));
		Call(a, "r", "event_co", [](lua_State *) { return 0; });
		Call(a, "r", "event_item", [](lua_State *L) { PushItem(L); return 1; });
		const auto r = Capture(a, &w, "r");
		std::set<std::string> causes;
		for (const auto &x : r.refused) {
			causes.insert(x.cause + " " + x.where);
		}
		TEST_ASSERT(causes.count("coroutine upvalue g:event_co^co"));
		TEST_ASSERT(causes.count("userdata:TestItem global held"));
		TEST_ASSERT_EQUALS(r.refused.size(), (size_t) 2);
		lua_close(a);
	}

	void ApplyIsAtomicTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		Call(a, "p", "event_add", [](lua_State *L) { lua_pushinteger(L, 3); return 1; });
		auto r = Capture(a, &w, "p");
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "p", kStateScript));
		const std::string fresh = Dump(b, "p");
		std::string error;
		zs::LuaApplyStats stats;
		std::optional<zs::LuaCapture> cap_holder;
		cap_holder.emplace(b, Hooks(&w));
		auto &cap = *cap_holder;
		// an upvalue of a function the script does not have here: nothing changes
		auto bad = r;
		bad.entries.push_back({zs::LuaEntryKind::kUpvalue, "g:nope", "x", "i\x02"});
		TEST_ASSERT(!cap.Apply(bad, stats, error));
		TEST_ASSERT(error.find("g:nope") != std::string::npos);
		TEST_ASSERT_EQUALS(Dump(b, "p"), fresh);
		// a module that is not loaded here: nothing changes
		bad = r;
		bad.entries.push_back({zs::LuaEntryKind::kGlobal, "", "lib", std::string("M\x04none", 6)});
		TEST_ASSERT(!cap.Apply(bad, stats, error));
		TEST_ASSERT_EQUALS(Dump(b, "p"), fresh);
		// a script not loaded here
		bad = r;
		bad.package = "npc_2";
		TEST_ASSERT(!cap.Apply(bad, stats, error));
		TEST_ASSERT(cap.Apply(r, stats, error));
		TEST_ASSERT(Dump(b, "p") != fresh);
		lua_close(a);
		cap_holder.reset(); // its registry ref goes before the state closes
		lua_close(b);
	}

	void ChecksumResetsTest()
	{
		using namespace zs_lua_test;
		zs::LuaScriptRecord r;
		r.package  = "npc_1";
		r.checksum = zs::LuaChecksum("local x = 1");
		r.entries.push_back({zs::LuaEntryKind::kUpvalue, "g:f", "x", "i\x04"});
		TEST_ASSERT(zs::DecideLuaLoad(zs::LuaChecksum("local x = 1"), r) == zs::LuaLoadAction::kApply);
		TEST_ASSERT(zs::DecideLuaLoad(zs::LuaChecksum("local x = 2"), r) == zs::LuaLoadAction::kResetChanged);
		r.entries.clear();
		r.refused.push_back({"function", "upvalue g:f^cb"});
		TEST_ASSERT(zs::DecideLuaLoad(zs::LuaChecksum("local x = 2"), r) == zs::LuaLoadAction::kResetChanged);
		TEST_ASSERT(zs::DecideLuaLoad(r.checksum, r) == zs::LuaLoadAction::kResetRefused);
	}

	void MalformedRefusedTest()
	{
		using namespace zs_lua_test;
		auto read = [](const zs::LuaScriptRecord &r, std::string &error) {
			zs::LuaState s;
			s.scripts[r.package] = r;
			zs::Blob blob;
			if (!zs::ParseBlob(Blob(s), blob, error)) {
				return false;
			}
			zs::LuaState out;
			std::vector<std::string> skipped;
			return zs::ReadLua(blob, out, skipped, error);
		};
		zs::LuaScriptRecord r;
		r.package  = "p";
		r.checksum = 1;
		std::string error;
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("T\x01" "s\x01k" "R\x01", 7)}};
		TEST_ASSERT(read(r, error)); // a table holding itself
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("R\x01", 2)}};
		TEST_ASSERT(!read(r, error)); // a back-reference to a table not written
		TEST_ASSERT(error.find("back-reference") != std::string::npos);
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("T\x01" "n" "i\x02", 4)}};
		TEST_ASSERT(!read(r, error)); // a nil key
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("s\x09" "ab", 4)}};
		TEST_ASSERT(!read(r, error)); // a string past the end
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("i\x02" "x", 3)}};
		TEST_ASSERT(!read(r, error)); // bytes after the value
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("U\x00" "i\x02", 4)}};
		TEST_ASSERT(!read(r, error)); // a metatable that is not a table
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", std::string("O\x09\x01" "12345678" "\x00", 12)}};
		TEST_ASSERT(!read(r, error)); // an object of an unknown class
		const std::string list("O\x07\x00" "\0\0\0\0\0\0\0\0" "\x00", 12);
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", list}};
		TEST_ASSERT(read(r, error)); // the entity list (class 7)
		TEST_ASSERT_EQUALS(zs::DescribeLuaValue(list), std::string("<EntityList 0 uid 0x0>"));
		r.entries = {{zs::LuaEntryKind::kGlobal, "", "a", "i\x02"}};
		r.refused = {{"function", "x"}};
		TEST_ASSERT(!read(r, error)); // entries and refusals
		r.refused.clear();
		TEST_ASSERT(read(r, error));
		r.package.clear();
		TEST_ASSERT(!read(r, error)); // no package

		// an entry of an unknown kind
		zs::Fields f;
		zs::NestedList l;
		zs::Fields e;
		e.Varint(zs::kTagLuaEntryKind, 3).Bytes(zs::kTagLuaEntryValue, "n");
		l.Add(zs::kKindLuaEntry, e);
		f.Bytes(zs::kTagLuaScriptPackage, "p").Fixed64(zs::kTagLuaScriptChecksum, 1).Nested(zs::kTagLuaScriptEntries, l);
		zs::StateBuilder b;
		b.Add(zs::kSectionLua, zs::LuaScriptUids({"p"}).at("p"), zs::kKindLuaScript, f);
		zs::Blob blob;
		TEST_ASSERT(zs::ParseBlob(b.Finish(zs::Header{}, error), blob, error));
		zs::LuaState out;
		std::vector<std::string> skipped;
		TEST_ASSERT(!zs::ReadLua(blob, out, skipped, error));
		// a record at another uid than its package's
		zs::StateBuilder b2;
		zs::LuaScriptRecord ok;
		ok.package = "p";
		b2.Add(zs::kSectionLua, zs::ContentUid(zs::kKindLuaScript, 1), zs::kKindLuaScript, zs::EncodeLuaScript(ok));
		TEST_ASSERT(zs::ParseBlob(b2.Finish(zs::Header{}, error), blob, error));
		TEST_ASSERT(!zs::ReadLua(blob, out, skipped, error));
		// a kind this build does not know is skipped
		zs::StateBuilder b3;
		b3.Add(zs::kSectionLua, zs::ContentUid(3, 1), 3, zs::Fields().Varint(1, 1)); // kind 2 is S5-9's encounters
		TEST_ASSERT(zs::ParseBlob(b3.Finish(zs::Header{}, error), blob, error));
		skipped.clear();
		TEST_ASSERT(zs::ReadLua(blob, out, skipped, error));
		TEST_ASSERT_EQUALS(skipped.size(), (size_t) 1);
	}

	void UidsTest()
	{
		const auto u = hs::zone_state::LuaScriptUids({"npc_1", "player", "npc_1", "global_npc"});
		TEST_ASSERT_EQUALS(u.size(), (size_t) 3);
		std::set<uint64> distinct;
		for (const auto &[p, uid] : u) {
			TEST_ASSERT((uid & hs::zone_state::kContentUidBit) != 0);
			TEST_ASSERT_EQUALS((uid >> 32) & 0x7fffffff, (uint64) hs::zone_state::kKindLuaScript);
			distinct.insert(uid);
		}
		TEST_ASSERT_EQUALS(distinct.size(), (size_t) 3);
		TEST_ASSERT(u == hs::zone_state::LuaScriptUids({"global_npc", "player", "npc_1"}));
	}

	void ReportTest()
	{
		namespace zs = hs::zone_state;
		zs::LuaRefusalReport rep;
		zs::LuaScriptRecord a;
		a.entries.resize(3);
		zs::LuaScriptRecord b;
		b.refused = {{"function", "x"}, {"function", "y"}, {"coroutine", "z"}};
		zs::LuaScriptRecord c;
		c.refused = {{"userdata:ItemInst", "w"}};
		zs::LuaScriptRecord d;
		d.refused = {{"function", "q"}};
		rep.Add(a);
		rep.Add(b);
		rep.Add(c);
		rep.Add(d);
		TEST_ASSERT_EQUALS(rep.scripts, (size_t) 4);
		TEST_ASSERT_EQUALS(rep.carried, (size_t) 1);
		TEST_ASSERT_EQUALS(rep.refused, (size_t) 3);
		TEST_ASSERT_EQUALS(rep.entries, (size_t) 3);
		TEST_ASSERT_EQUALS(rep.scripts_by_cause["function"], (size_t) 2);
		TEST_ASSERT_EQUALS(rep.values_by_cause["function"], (size_t) 3);
		const auto lines = rep.Lines();
		TEST_ASSERT_EQUALS(lines.size(), (size_t) 4);
		TEST_ASSERT_EQUALS(lines[0], std::string("scripts 4 carried 1 refused 3 values carried 3"));
		TEST_ASSERT_EQUALS(lines[1], std::string("cause function: 2 script(s), 3 value(s)"));
	}

	void SchemaTest()
	{
		namespace zs = hs::zone_state;
		const auto *s = zs::FindSection(zs::kSectionLua);
		TEST_ASSERT(s != nullptr);
		TEST_ASSERT_EQUALS(std::string(s->name), std::string("lua"));
		TEST_ASSERT(s->droppable);
		size_t tags = 0;
		for (const auto &t : zs::kTags) {
			if (t.section == zs::kSectionLua) {
				++tags;
			}
		}
		TEST_ASSERT_EQUALS(tags, (size_t) 20); // S5-8's 11, S5-9's encounter (5) and registration (4)
	}

	// Review fix: a key "on.say" and the nested on.say were one path, so the wrong function came back.
	void PathsDoNotCollideTest()
	{
		using namespace zs_lua_test;
		const char *src = R"lua(
handlers = { ["on.say"] = function() return "f1" end, on = { say = function() return "f2" end },
	["x^y"] = function() return "f3" end, x = function() return "f4" end }
local cur = nil
function pick(k) cur = handlers[k] end
function dump() return cur and cur() or "none" end
)lua";
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", src));
		Call(a, "p", "pick", [](lua_State *L) { lua_pushstring(L, "on.say"); return 1; });
		TEST_ASSERT_EQUALS(Dump(a, "p"), std::string("f1"));
		auto r = Capture(a, &w, "p");
		TEST_ASSERT(r.refused.empty());
		bool quoted = false;
		for (const auto &e : r.entries) {
			if (e.name == "cur") {
				quoted = zs::DescribeLuaValue(e.value) == "fn:g:handlers[\"on.say\"]";
			}
		}
		TEST_ASSERT(quoted);
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "p", src));
		std::string error;
		zs::LuaApplyStats stats;
		{
			zs::LuaCapture cap(b, Hooks(&w));
			TEST_ASSERT(cap.Apply(r, stats, error));
		}
		TEST_ASSERT_EQUALS(Dump(b, "p"), std::string("f1"));
		// a key holding '^' is not an upvalue step
		Call(a, "p", "pick", [](lua_State *L) { lua_pushstring(L, "x^y"); return 1; });
		r = Capture(a, &w, "p");
		{
			zs::LuaCapture cap(b, Hooks(&w));
			TEST_ASSERT(cap.Apply(r, stats, error));
		}
		TEST_ASSERT_EQUALS(Dump(b, "p"), std::string("f3"));
		lua_close(a);
		lua_close(b);
	}

	// Without debug information two upvalues share a name, so two functions can share a path: what names them is
	// refused, never put back as the other function.
	void AmbiguousPathRefusedTest()
	{
		using namespace zs_lua_test;
		const std::string bytes = Stripped(R"lua(
local function g1() return "g1" end
local function g2() return "g2" end
local cur = nil
function both() return g1() .. g2() end
function pick() cur = g2 end
function dump() return cur and cur() or "none" end
)lua");
		TEST_ASSERT(!bytes.empty());
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(LoadBytes(a, "p", bytes));
		Call(a, "p", "pick", [](lua_State *) { return 0; });
		const auto r = Capture(a, &w, "p");
		TEST_ASSERT(r.entries.empty());
		bool ambiguous = false;
		for (const auto &x : r.refused) {
			ambiguous = ambiguous || x.cause == zs::kLuaCauseAmbiguous;
		}
		TEST_ASSERT(ambiguous);
		lua_close(a);
	}

	// Review fix: a handler that removed itself came back after a load (the record said nothing about it).
	void RemovedHandlerStaysRemovedTest()
	{
		using namespace zs_lua_test;
		const char *src = R"lua(
said = 0
function event_say() said = said + 1; event_say = nil end
function dump() return tostring(said) .. "," .. tostring(event_say ~= nil) end
)lua";
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", src));
		TEST_ASSERT(Capture(a, &w, "p").entries.size() == 1); // said only: event_say is code as the load left it
		Call(a, "p", "event_say", [](lua_State *) { return 0; });
		TEST_ASSERT_EQUALS(Dump(a, "p"), std::string("1,false"));
		const auto r = Capture(a, &w, "p");
		TEST_ASSERT(r.refused.empty());
		bool tomb = false;
		for (const auto &e : r.entries) {
			tomb = tomb || (e.kind == zs::LuaEntryKind::kGlobal && e.name == "event_say" && e.value == "n");
		}
		TEST_ASSERT(tomb);
		lua_State *b = NewState();
		TEST_ASSERT(Load(b, "p", src));
		TEST_ASSERT(EnvType(b, "p", "event_say") == LUA_TFUNCTION);
		std::string error;
		zs::LuaApplyStats stats;
		{
			zs::LuaCapture cap(b, Hooks(&w));
			TEST_ASSERT(cap.Apply(r, stats, error));
		}
		TEST_ASSERT(EnvType(b, "p", "event_say") == LUA_TNIL);
		TEST_ASSERT_EQUALS(Dump(b, "p"), std::string("1,false"));
		TEST_ASSERT(Capture(b, &w, "p") == r);
		lua_close(a);
		lua_close(b);
	}

	// Review fix: a table a script keeps from inside a module was copied, so two scripts stopped sharing it.
	void ModuleTablesSharedTest()
	{
		using namespace zs_lua_test;
		const char *src = R"lua(
local reg = require("reg").registry
local seen = 0
function add(k) reg[k] = true; seen = seen + 1 end
function dump() local n = 0; for _ in pairs(reg) do n = n + 1 end; return tostring(n) .. "," .. tostring(seen) end
)lua";
		auto fresh = []() {
			lua_State *L = NewState();
			luaL_dostring(L, "package.loaded['reg'] = {registry = {}, deep = {more = {}}}");
			return L;
		};
		World w;
		lua_State *a = fresh();
		TEST_ASSERT(Load(a, "s1", src));
		TEST_ASSERT(Load(a, "s2", src));
		Call(a, "s1", "add", [](lua_State *L) { lua_pushstring(L, "x"); return 1; });
		const auto r1 = Capture(a, &w, "s1");
		const auto r2 = Capture(a, &w, "s2");
		TEST_ASSERT(r1.refused.empty());
		bool named = false;
		for (const auto &e : r1.entries) {
			if (e.name == "reg") {
				named = zs::DescribeLuaValue(e.value) == "module:reg.registry";
			}
		}
		TEST_ASSERT(named);
		lua_State *b = fresh();
		TEST_ASSERT(Load(b, "s1", src));
		TEST_ASSERT(Load(b, "s2", src));
		std::string error;
		zs::LuaApplyStats stats;
		{
			zs::LuaCapture cap(b, Hooks(&w));
			TEST_ASSERT(cap.Apply(r1, stats, error));
		}
		TEST_ASSERT_EQUALS(Dump(b, "s1"), std::string("0,1")); // the module's state is not the script's
		Call(b, "s1", "add", [](lua_State *L) { lua_pushstring(L, "y"); return 1; });
		TEST_ASSERT_EQUALS(Dump(b, "s2"), std::string("1,0")); // still one table
		(void) r2;
		lua_close(a);
		lua_close(b);
	}

	// Review fix: #zonestate load reloads a script; when that load fails the running script is put back.
	void KeepAndRestoreScriptTest()
	{
		using namespace zs_lua_test;
		World w;
		lua_State *a = NewState();
		TEST_ASSERT(Load(a, "p", kStateScript));
		Call(a, "p", "event_add", [](lua_State *L) { lua_pushinteger(L, 4); return 1; });
		const std::string before = Dump(a, "p");
		const auto r = Capture(a, &w, "p");
		const int kept = zs::LuaKeepScript(a, "p");
		// a reload that ran part of a chunk: a new environment and baseline
		TEST_ASSERT(Load(a, "p", "function dump() return 'other' end"));
		TEST_ASSERT_EQUALS(Dump(a, "p"), std::string("other"));
		zs::LuaRestoreScript(a, "p", kept);
		TEST_ASSERT_EQUALS(Dump(a, "p"), before);
		TEST_ASSERT(Capture(a, &w, "p") == r); // the baseline is the old one again
		const int top = lua_gettop(a);
		zs::LuaReleaseScript(a, zs::LuaKeepScript(a, "p"));
		TEST_ASSERT_EQUALS(lua_gettop(a), top);
		lua_close(a);
	}
};
