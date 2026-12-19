#pragma once

// Encounters by function name and the add-on section (docs/server/zone-state.md 3.9, 3.10, 16.11; slice S5-9).
// An encounter script is loaded the way LuaParser::LoadScript loads it; its event_encounter_load registers functions
// through a stand-in for eq.register_*_event that keeps the function values, as the zone's registry does. Each is
// named as the zone state names it (LuaCapture::NameFunction), written into a state blob with the script's state, read
// back, and put into a second Lua state that loaded the same script without running event_encounter_load: the names
// find the second state's functions again (PushFunction), and the fight goes on from the carried state. A function made
// at runtime (an inline function(e) ... end) has no name and refuses the encounter. Then the load decision, malformed
// records, and the add-on records with the canonical add-on value format.

#include "common/zone_state/addon_records.h"
#include "common/zone_state/format.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"
#include "tests/zone_state_lua_test.h"
#include "zone/zone_state_lua_capture.h"

#include "lua.hpp"

#include <set>
#include <string>
#include <vector>

namespace zs_enc_test {

namespace zs = hs::zone_state;

// A raid encounter in miniature: phases kept in file-level locals, handlers as file-level local functions and a global
// one, a helper table of handlers, and a function of the global table.
inline const char *kEncounter = R"lua(
local phase = 0
local adds = {}
local boss = nil
local function Boss_Combat(e) phase = 1; return "engaged" end
local function Boss_Hp(e) phase = phase + 1; return "phase " .. phase end
local function Add_Death(e) adds[#adds + 1] = e; return "adds " .. #adds end
local H = {}
function H.timer(e) return "timer in phase " .. phase end
function Boss_Death(e) phase = 99; return "dead" end
function event_encounter_load(e)
	register(1, "npc_100", Boss_Combat)
	register(2, "npc_100", Boss_Hp)
	register(3, "npc_101", Add_Death)
	register(4, "npc_100", H.timer)
	register(5, "npc_100", Boss_Death)
	register(6, "player", print)
end
function dump() return "phase " .. phase .. " adds " .. #adds end
)lua";

// The same encounter with one inline registration, as the 15 rewritten files had.
inline const char *kInline = R"lua(
local phase = 0
local function Boss_Combat(e) phase = 1 end
function event_encounter_load(e)
	register(1, "npc_100", Boss_Combat)
	register(2, "npc_100", function(e) phase = phase + 1 end)
end
)lua";

// What the zone's registry holds: (event, target, function) in order.
struct Registry {
	std::vector<std::pair<int, std::string>> keys;
	int                                      ref = LUA_NOREF; // a table of the functions, 1..n
};

inline int Register(lua_State *L)
{
	auto *reg = static_cast<Registry *>(lua_touserdata(L, lua_upvalueindex(1)));
	reg->keys.emplace_back(static_cast<int>(luaL_checkinteger(L, 1)), luaL_checkstring(L, 2));
	lua_rawgeti(L, LUA_REGISTRYINDEX, reg->ref);
	lua_pushvalue(L, 3);
	lua_rawseti(L, -2, static_cast<lua_Integer>(reg->keys.size()));
	lua_pop(L, 1);
	return 0;
}

inline void InstallRegister(lua_State *L, Registry &reg)
{
	lua_newtable(L);
	reg.ref = luaL_ref(L, LUA_REGISTRYINDEX);
	lua_pushlightuserdata(L, &reg);
	lua_pushcclosure(L, Register, 1);
	lua_setglobal(L, "register");
}

// Runs the encounter's event_encounter_load, as eq.load_encounter does.
inline void LoadEncounter(lua_State *L, const std::string &package)
{
	lua_getfield(L, LUA_REGISTRYINDEX, package.c_str());
	lua_getfield(L, -1, "event_encounter_load");
	lua_pushnil(L);
	lua_pcall(L, 1, 0, 0);
	lua_pop(L, 1);
}

// The registrations as a save writes them (zone/zone_state_lua.cpp, GatherZoneState).
inline zs::LuaEncounterRecord Gather(lua_State *L, const Registry &reg, const std::string &name, zs_lua_test::World *w)
{
	zs::LuaEncounterRecord r;
	r.name     = name;
	r.filename = "quests/zone/encounters/" + name + ".lua";
	r.checksum = 7;
	zs::LuaCapture cap(L, zs_lua_test::Hooks(w));
	lua_rawgeti(L, LUA_REGISTRYINDEX, reg.ref);
	for (size_t i = 0; i < reg.keys.size(); ++i) {
		lua_rawgeti(L, -1, static_cast<lua_Integer>(i + 1));
		std::string fn, cause;
		if (cap.NameFunction(zs::LuaEncounterPackage(name), -1, fn, cause)) {
			r.registrations.push_back({reg.keys[i].second, static_cast<uint32>(reg.keys[i].first), fn});
		} else {
			r.refused.push_back({cause, reg.keys[i].second + " event " + std::to_string(reg.keys[i].first)});
		}
		lua_pop(L, 1);
	}
	lua_pop(L, 1);
	if (!r.refused.empty()) {
		r.registrations.clear();
	}
	return r;
}

// Calls the function a name gives in `package` with one argument (a string); its string result.
inline std::string CallNamed(lua_State *L, zs::LuaCapture &cap, const std::string &package, const std::string &name,
	const char *arg = "e")
{
	std::string error;
	if (!cap.PushFunction(package, name, error)) {
		return "missing: " + error;
	}
	lua_pushstring(L, arg);
	if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
		std::string e = lua_tostring(L, -1);
		lua_pop(L, 1);
		return "error: " + e;
	}
	std::string out = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
	lua_pop(L, 1);
	return out;
}

inline std::string Blob(const zs::LuaState &s)
{
	zs::StateBuilder b;
	zs::AddLua(b, s);
	std::string error;
	return b.Finish(zs::Header{}, error);
}

// Add-on value format bytes (zone/addon_sandbox.cpp).
inline std::string U32(uint32 v)
{
	std::string s;
	for (int i = 0; i < 4; ++i) {
		s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
	}
	return s;
}
inline std::string S(const std::string &v) { return "s" + U32(static_cast<uint32>(v.size())) + v; }
inline std::string I(int64 v)
{
	std::string s = "i";
	for (int i = 0; i < 8; ++i) {
		s.push_back(static_cast<char>((static_cast<uint64>(v) >> (8 * i)) & 0xff));
	}
	return s;
}
inline std::string T(const std::vector<std::pair<std::string, std::string>> &pairs)
{
	std::string s = "T" + U32(static_cast<uint32>(pairs.size()));
	for (const auto &[k, v] : pairs) {
		s += k + v;
	}
	return s;
}

} // namespace zs_enc_test

class ZoneStateEncounterTest : public Test::Suite {
public:
	ZoneStateEncounterTest()
	{
		TEST_ADD(ZoneStateEncounterTest::RoundTripByNameTest);
		TEST_ADD(ZoneStateEncounterTest::InlineFunctionRefusedTest);
		TEST_ADD(ZoneStateEncounterTest::DecideTest);
		TEST_ADD(ZoneStateEncounterTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateEncounterTest::UidsTest);
		TEST_ADD(ZoneStateEncounterTest::CanonicalAddonValueTest);
		TEST_ADD(ZoneStateEncounterTest::AddonRoundTripTest);
		TEST_ADD(ZoneStateEncounterTest::AddonMalformedTest);
		TEST_ADD(ZoneStateEncounterTest::SchemaTest);
		TEST_ADD(ZoneStateEncounterTest::RegistrationOrderTest);
		TEST_ADD(ZoneStateEncounterTest::UncarriedScriptTest);
		TEST_ADD(ZoneStateEncounterTest::AddonLoadDecisionTest);
	}

private:
	void RoundTripByNameTest()
	{
		using namespace zs_enc_test;
		zs_lua_test::World w;
		const std::string pkg = zs::LuaEncounterPackage("raid");
		TEST_ASSERT_EQUALS(pkg, std::string("encounter_raid"));

		lua_State *a = zs_lua_test::NewState();
		Registry ra;
		InstallRegister(a, ra);
		TEST_ASSERT(zs_lua_test::Load(a, pkg, kEncounter));
		LoadEncounter(a, pkg);
		TEST_ASSERT_EQUALS(ra.keys.size(), (size_t) 6);
		// the fight: engaged, two hp phases, one add dead
		{
			zs::LuaCapture cap(a, zs_lua_test::Hooks(&w));
			lua_rawgeti(a, LUA_REGISTRYINDEX, ra.ref);
			for (int i : {1, 2, 2}) {
				lua_rawgeti(a, -1, i);
				lua_pushnil(a);
				lua_pcall(a, 1, 0, 0);
			}
			lua_rawgeti(a, -1, 3);
			lua_pushstring(a, "add");
			lua_pcall(a, 1, 0, 0);
			lua_pop(a, 1);
		}
		TEST_ASSERT_EQUALS(zs_lua_test::Dump(a, pkg), std::string("phase 3 adds 1"));

		zs::LuaState s;
		s.encounters["raid"] = Gather(a, ra, "raid", &w);
		s.scripts[pkg]       = zs_lua_test::Capture(a, &w, pkg);
		const auto &e        = s.encounters["raid"];
		TEST_ASSERT(e.refused.empty());
		TEST_ASSERT_EQUALS(e.registrations.size(), (size_t) 6);
		TEST_ASSERT_EQUALS(zs::DescribeLuaValue(e.registrations[0].function),
			std::string("fn:g:event_encounter_load^Boss_Combat"));
		TEST_ASSERT_EQUALS(zs::DescribeLuaValue(e.registrations[3].function), std::string("fn:g:event_encounter_load^H.timer"));
		TEST_ASSERT_EQUALS(zs::DescribeLuaValue(e.registrations[4].function), std::string("fn:g:Boss_Death"));
		TEST_ASSERT_EQUALS(zs::DescribeLuaValue(e.registrations[5].function), std::string("_G.print"));
		TEST_ASSERT_EQUALS(e.registrations[2].target, std::string("npc_101"));
		TEST_ASSERT_EQUALS(e.registrations[2].event, (uint32) 3);
		TEST_ASSERT(s.scripts[pkg].refused.empty());

		// through a blob
		const std::string bytes = Blob(s);
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(bytes, blob, error));
		zs::LuaState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadLua(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(read == s);
		TEST_ASSERT_EQUALS(Blob(read), bytes);
		TEST_ASSERT(skipped.empty());

		// into a fresh state: the script loaded, event_encounter_load not run, its state put back, each function
		// found by its name
		lua_State *b = zs_lua_test::NewState();
		Registry rb;
		InstallRegister(b, rb);
		TEST_ASSERT(zs_lua_test::Load(b, pkg, kEncounter));
		TEST_ASSERT_EQUALS(zs_lua_test::Dump(b, pkg), std::string("phase 0 adds 0"));
		std::string why;
		TEST_ASSERT(zs::DecideEncounterLoad(true, 7, read.encounters["raid"], &read.scripts[pkg], why) ==
			zs::LuaLoadAction::kApply);
		{ // the capture goes before its state closes (its destructor unrefs in it)
		zs::LuaCapture cap(b, zs_lua_test::Hooks(&w));
		zs::LuaApplyStats stats;
		TEST_ASSERT(cap.Apply(read.scripts[pkg], stats, error));
		TEST_ASSERT_EQUALS(zs_lua_test::Dump(b, pkg), std::string("phase 3 adds 1"));
		const auto &regs = read.encounters["raid"].registrations;
		// the next phase line: the carried hp handler goes on from phase 3
		TEST_ASSERT_EQUALS(CallNamed(b, cap, pkg, regs[1].function), std::string("phase 4"));
		TEST_ASSERT_EQUALS(CallNamed(b, cap, pkg, regs[3].function), std::string("timer in phase 4"));
		TEST_ASSERT_EQUALS(CallNamed(b, cap, pkg, regs[2].function, "add2"), std::string("adds 2"));
		TEST_ASSERT_EQUALS(CallNamed(b, cap, pkg, regs[4].function), std::string("dead"));
		std::string err;
		TEST_ASSERT(cap.PushFunction(pkg, regs[5].function, err));
		lua_getglobal(b, "print");
		TEST_ASSERT(lua_rawequal(b, -1, -2));
		lua_pop(b, 2);
		// a name the script does not have here
		TEST_ASSERT(!cap.PushFunction(pkg, std::string("F") + char(5) + "g:nop", err));
		TEST_ASSERT(!cap.PushFunction(pkg, "s\x01x", err)); // not a function value
		TEST_ASSERT(!cap.PushFunction("encounter_none", regs[0].function, err));
		}
		lua_close(a);
		lua_close(b);
	}

	void InlineFunctionRefusedTest()
	{
		using namespace zs_enc_test;
		zs_lua_test::World w;
		const std::string pkg = zs::LuaEncounterPackage("inline");
		lua_State *L = zs_lua_test::NewState();
		Registry reg;
		InstallRegister(L, reg);
		TEST_ASSERT(zs_lua_test::Load(L, pkg, kInline));
		LoadEncounter(L, pkg);
		const auto r = Gather(L, reg, "inline", &w);
		TEST_ASSERT(r.registrations.empty());
		TEST_ASSERT_EQUALS(r.refused.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(r.refused[0].cause, std::string(zs::kLuaCauseFunction));
		TEST_ASSERT_EQUALS(r.refused[0].where, std::string("npc_100 event 2"));
		std::string why;
		TEST_ASSERT(zs::DecideEncounterLoad(true, 7, r, nullptr, why) == zs::LuaLoadAction::kResetRefused);
		TEST_ASSERT(why.find("npc_100 event 2") != std::string::npos);
		// the record round trips with its refusal
		zs::LuaState s;
		s.encounters["inline"] = r;
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(Blob(s), blob, error));
		zs::LuaState read;
		std::vector<std::string> skipped;
		TEST_ASSERT(zs::ReadLua(blob, read, skipped, error));
		TEST_ASSERT(read == s);
		// not a function at all
		{ // the capture goes before its state closes (its destructor unrefs in it)
		zs::LuaCapture cap(L, zs_lua_test::Hooks(&w));
		lua_pushinteger(L, 3);
		std::string fn, cause;
		TEST_ASSERT(!cap.NameFunction(pkg, -1, fn, cause));
		TEST_ASSERT_EQUALS(cause, std::string("not a function"));
		lua_getglobal(L, "print");
		TEST_ASSERT(!cap.NameFunction("encounter_none", -1, fn, cause));
		TEST_ASSERT_EQUALS(cause, std::string("not loaded"));
		lua_pop(L, 2);
		}
		lua_close(L);
	}

	void DecideTest()
	{
		namespace zs = hs::zone_state;
		zs::LuaEncounterRecord r;
		r.name     = "e";
		r.filename = "f.lua";
		r.checksum = 5;
		std::string why;
		TEST_ASSERT(zs::DecideEncounterLoad(true, 5, r, nullptr, why) == zs::LuaLoadAction::kApply);
		TEST_ASSERT(why.empty());
		TEST_ASSERT(zs::DecideEncounterLoad(true, 6, r, nullptr, why) == zs::LuaLoadAction::kResetChanged);
		TEST_ASSERT_EQUALS(why, std::string("its script changed since the save"));
		TEST_ASSERT(zs::DecideEncounterLoad(false, 0, r, nullptr, why) == zs::LuaLoadAction::kResetChanged);
		TEST_ASSERT_EQUALS(why, std::string("its script does not load here"));
		zs::LuaScriptRecord s;
		s.package  = "encounter_e";
		s.checksum = 5;
		TEST_ASSERT(zs::DecideEncounterLoad(true, 5, r, &s, why) == zs::LuaLoadAction::kApply);
		s.refused = {{"function", "upvalue g:x^cb"}};
		TEST_ASSERT(zs::DecideEncounterLoad(true, 5, r, &s, why) == zs::LuaLoadAction::kResetRefused);
		s.refused.clear();
		s.checksum = 4;
		TEST_ASSERT(zs::DecideEncounterLoad(true, 5, r, &s, why) == zs::LuaLoadAction::kResetChanged);
		// no script at the save: nothing to compare (functions of _G or a module only)
		r.filename.clear();
		TEST_ASSERT(zs::DecideEncounterLoad(false, 0, r, nullptr, why) == zs::LuaLoadAction::kApply);
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		auto read = [](const zs::Fields &f, uint64 uid, std::string &error) {
			zs::StateBuilder b;
			b.Add(zs::kSectionLua, uid, zs::kKindLuaEncounter, f);
			zs::Blob blob;
			if (!zs::ParseBlob(b.Finish(zs::Header{}, error), blob, error)) {
				return false;
			}
			zs::LuaState out;
			std::vector<std::string> skipped;
			return zs::ReadLua(blob, out, skipped, error);
		};
		const uint64 uid = zs::LuaEncounterUids({"e"}).at("e");
		std::string error;
		zs::LuaEncounterRecord r;
		r.name          = "e";
		r.registrations = {{"npc_1", 3, std::string("F\x04g:fn", 6)}};
		TEST_ASSERT_MSG(read(zs::EncodeLuaEncounter(r), uid, error), error.c_str());
		// at another uid
		TEST_ASSERT(!read(zs::EncodeLuaEncounter(r), zs::ContentUid(zs::kKindLuaEncounter, 1), error));
		// a function that is not a function value
		auto bad = r;
		bad.registrations[0].function = std::string("s\x01x", 3);
		TEST_ASSERT(!read(zs::EncodeLuaEncounter(bad), uid, error));
		bad.registrations[0].function = std::string("F\x09g:fn", 6); // runs past the end
		TEST_ASSERT(!read(zs::EncodeLuaEncounter(bad), uid, error));
		// no target
		bad = r;
		bad.registrations[0].target.clear();
		TEST_ASSERT(!read(zs::EncodeLuaEncounter(bad), uid, error));
		// both registrations and refusals
		bad = r;
		bad.refused = {{"function", "npc_1 event 3"}};
		TEST_ASSERT(!read(zs::EncodeLuaEncounter(bad), uid, error));
		// no name
		bad = r;
		bad.name.clear();
		TEST_ASSERT(!read(zs::EncodeLuaEncounter(bad), zs::ContentUid(zs::kKindLuaEncounter, 1), error));
		// twice (two uids)
		{
			zs::StateBuilder b;
			b.Add(zs::kSectionLua, uid, zs::kKindLuaEncounter, zs::EncodeLuaEncounter(r));
			b.Add(zs::kSectionLua, uid + 1, zs::kKindLuaEncounter, zs::EncodeLuaEncounter(r));
			zs::Blob blob;
			TEST_ASSERT(zs::ParseBlob(b.Finish(zs::Header{}, error), blob, error));
			zs::LuaState out;
			std::vector<std::string> skipped;
			TEST_ASSERT(!zs::ReadLua(blob, out, skipped, error));
		}
		// a kind this build does not know is skipped
		{
			zs::StateBuilder b;
			b.Add(zs::kSectionLua, zs::ContentUid(3, 1), 3, zs::Fields().Varint(1, 1));
			zs::Blob blob;
			TEST_ASSERT(zs::ParseBlob(b.Finish(zs::Header{}, error), blob, error));
			zs::LuaState out;
			std::vector<std::string> skipped;
			TEST_ASSERT(zs::ReadLua(blob, out, skipped, error));
			TEST_ASSERT_EQUALS(skipped.size(), (size_t) 1);
		}
	}

	void UidsTest()
	{
		namespace zs = hs::zone_state;
		const auto e = zs::LuaEncounterUids({"omm", "hanvar", "omm"});
		const auto s = zs::LuaScriptUids({"omm", "hanvar"});
		TEST_ASSERT_EQUALS(e.size(), (size_t) 2);
		for (const auto &[n, uid] : e) {
			TEST_ASSERT_EQUALS((uid >> 32) & 0x7fffffff, (uint64) zs::kKindLuaEncounter);
			TEST_ASSERT(uid != s.at(n)); // a script and an encounter of one name never share a uid
		}
		const auto a = zs::AddonUids({"smoke_core", "smoke_lib"});
		for (const auto &[n, uid] : a) {
			TEST_ASSERT_EQUALS((uid >> 32) & 0x7fffffff, (uint64) zs::kKindAddon);
		}
	}

	void CanonicalAddonValueTest()
	{
		using namespace zs_enc_test;
		namespace zs = hs::zone_state;
		// one table, two iteration orders (as two Lua states may give): one canonical form
		const std::string a = T({{S("b"), I(2)}, {S("a"), T({{I(1), S("x")}, {I(2), S("y")}})}, {"t", "f"}});
		const std::string b = T({{"t", "f"}, {S("a"), T({{I(2), S("y")}, {I(1), S("x")}})}, {S("b"), I(2)}});
		std::string ca, cb;
		TEST_ASSERT(zs::CanonicalAddonValue(a, ca));
		TEST_ASSERT(zs::CanonicalAddonValue(b, cb));
		TEST_ASSERT_EQUALS(ca, cb);
		TEST_ASSERT_EQUALS(ca.size(), a.size());
		std::string again;
		TEST_ASSERT(zs::CanonicalAddonValue(ca, again));
		TEST_ASSERT_EQUALS(again, ca);
		// scalars as they are
		TEST_ASSERT(zs::CanonicalAddonValue(S("hello"), again));
		TEST_ASSERT_EQUALS(again, S("hello"));
		TEST_ASSERT(zs::CanonicalAddonValue("n", again));
		// refused: a nil key, a key twice, trailing bytes, a table key, truncated, an unknown tag
		TEST_ASSERT(!zs::CanonicalAddonValue(T({{"n", I(1)}}), again));
		TEST_ASSERT(!zs::CanonicalAddonValue(T({{S("k"), I(1)}, {S("k"), I(2)}}), again));
		TEST_ASSERT(!zs::CanonicalAddonValue(S("x") + "n", again));
		TEST_ASSERT(!zs::CanonicalAddonValue(T({{T({}), I(1)}}), again));
		TEST_ASSERT(!zs::CanonicalAddonValue(S("x").substr(0, 4), again));
		TEST_ASSERT(!zs::CanonicalAddonValue("q", again));
		TEST_ASSERT(again.empty());
	}

	void AddonRoundTripTest()
	{
		using namespace zs_enc_test;
		namespace zs = hs::zone_state;
		zs::AddonState s;
		zs::AddonRecord &core = s.addons["smoke_core"];
		core.name    = "smoke_core";
		core.version = "1.2.0";
		zs::CanonicalAddonValue(T({{S("count"), I(7)}, {S("phase"), S("two")}}), core.state);
		core.timers  = {{"pulse", 5000, 1234, true, ""}, {"late", 0, -20, false, std::string()}};
		zs::CanonicalAddonValue(T({{S("n"), I(1)}}), core.timers[0].data);
		core.errors = 2;
		zs::AddonRecord &off = s.addons["smoke_off"];
		off.name         = "smoke_off";
		off.disabled     = true;
		off.disabled_why = "it raised 10 errors";
		zs::AddonRecord &bad = s.addons["smoke_bad"];
		bad.name          = "smoke_bad";
		bad.state_refused = "state.cb is a function, which cannot be saved";

		zs::StateBuilder b;
		zs::AddAddons(b, s);
		std::string error;
		const std::string bytes = b.Finish(zs::Header{}, error);
		zs::Blob blob;
		TEST_ASSERT(zs::ParseBlob(bytes, blob, error));
		zs::AddonState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadAddons(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(read == s);
		TEST_ASSERT_EQUALS(read.addons["smoke_core"].timers[1].remaining_ms, (int64) -20);
		zs::StateBuilder b2;
		zs::AddAddons(b2, read);
		TEST_ASSERT_EQUALS(b2.Finish(zs::Header{}, error), bytes);
		// an empty state writes nothing
		zs::StateBuilder b3;
		zs::AddAddons(b3, zs::AddonState{});
		TEST_ASSERT(zs::ParseBlob(b3.Finish(zs::Header{}, error), blob, error));
		TEST_ASSERT(zs::ReadAddons(blob, read, skipped, error));
		TEST_ASSERT(read.addons.empty());
	}

	void AddonMalformedTest()
	{
		using namespace zs_enc_test;
		namespace zs = hs::zone_state;
		auto read = [](const zs::AddonRecord &r, uint64 uid, std::string &error) {
			zs::StateBuilder b;
			b.Add(zs::kSectionAddons, uid, zs::kKindAddon, zs::EncodeAddon(r));
			zs::Blob blob;
			if (!zs::ParseBlob(b.Finish(zs::Header{}, error), blob, error)) {
				return false;
			}
			zs::AddonState out;
			std::vector<std::string> skipped;
			return zs::ReadAddons(blob, out, skipped, error);
		};
		const uint64 uid = zs::AddonUids({"a"}).at("a");
		std::string error;
		zs::AddonRecord r;
		r.name = "a";
		zs::CanonicalAddonValue(T({{S("k"), I(1)}}), r.state);
		TEST_ASSERT_MSG(read(r, uid, error), error.c_str());
		TEST_ASSERT(!read(r, zs::ContentUid(zs::kKindAddon, 1), error)); // another uid
		auto x = r;
		x.state = T({{S("k"), I(1)}, {S("a"), I(2)}}); // not canonical (keys out of order)
		TEST_ASSERT(!read(x, uid, error));
		x = r;
		x.state_refused = "why";
		TEST_ASSERT(!read(x, uid, error)); // a state and a refusal
		x = r;
		x.timers = {{"t", 1, 1, false, ""}, {"t", 2, 2, false, ""}};
		TEST_ASSERT(!read(x, uid, error)); // a timer twice
		x = r;
		x.timers = {{"t", 1, 1, false, "zz"}};
		TEST_ASSERT(!read(x, uid, error)); // timer data that does not read
		x = r;
		x.name.clear();
		TEST_ASSERT(!read(x, uid, error));
	}

	// Two encounters on one target: the saved position of each registration survives the codec, and the order a load
	// puts the list in is the saved one, whatever order the encounters were set up in (review finding: SetUpEncounter
	// appends, and the encounters are set up in name order).
	void RegistrationOrderTest()
	{
		namespace zs = hs::zone_state;
		const std::string fn("F\x04g:fn", 6);
		zs::LuaState st;
		auto &zeta = st.encounters["zeta"];
		zeta.name          = "zeta";
		zeta.registrations = {{"npc_1", 3, fn, 0}, {"player", 5, fn, 1}};
		auto &alpha = st.encounters["alpha"];
		alpha.name          = "alpha";
		alpha.registrations = {{"npc_1", 3, fn, 1}, {"npc_1", 4, fn, 2}, {"player", 5, fn, 0}};

		zs::StateBuilder b;
		zs::AddLua(b, st);
		std::string error;
		zs::Blob blob;
		TEST_ASSERT_MSG(zs::ParseBlob(b.Finish(zs::Header{}, error), blob, error), error.c_str());
		zs::LuaState read;
		std::vector<std::string> skipped;
		TEST_ASSERT_MSG(zs::ReadLua(blob, read, skipped, error), error.c_str());
		TEST_ASSERT(read == st);
		TEST_ASSERT_EQUALS(read.encounters["alpha"].registrations[1].position, (uint32) 2);

		const std::set<std::string> carried = {"alpha", "zeta"};
		// set up alpha first, then zeta: npc_1 is [alpha, alpha, zeta] after the appends; saved [zeta, alpha, alpha]
		auto order = zs::LoadedRegistrationOrder("npc_1", {"alpha", "alpha", "zeta"}, read.encounters, carried);
		TEST_ASSERT(order == (std::vector<size_t>{2, 0, 1}));
		order = zs::LoadedRegistrationOrder("player", {"alpha", "zeta"}, read.encounters, carried);
		TEST_ASSERT(order == (std::vector<size_t>{0, 1}));
		// an encounter kept as it was (not carried) fills the positions the carried ones' saved positions leave over:
		// here the saved positions 0-2 are all carried, so the kept entry goes after them
		order = zs::LoadedRegistrationOrder("npc_1", {"kept", "alpha", "alpha", "zeta"}, read.encounters, carried);
		TEST_ASSERT(order == (std::vector<size_t>{3, 1, 2, 0}));
		// the live case (zs_encounter.sh, wave 6): saved [alpha, kept] on "player" (alpha at 0); the load in place
		// removed alpha's entry and appended it after the kept one: alpha goes back to the front
		order = zs::LoadedRegistrationOrder("player", {"kept", "alpha"}, read.encounters, {"alpha"});
		TEST_ASSERT(order == (std::vector<size_t>{1, 0}));
		// zeta saved at position 1 on "player": with a kept entry before it, it stays second
		order = zs::LoadedRegistrationOrder("player", {"kept", "zeta"}, read.encounters, {"zeta"});
		TEST_ASSERT(order == (std::vector<size_t>{0, 1}));
		// nothing carried: the list as it is
		order = zs::LoadedRegistrationOrder("npc_1", {"alpha", "zeta"}, read.encounters, {});
		TEST_ASSERT(order == (std::vector<size_t>{0, 1}));
	}

	// The script of an encounter that did not carry, when the state has a record of its own state (review finding:
	// it was neither applied nor reset).
	void UncarriedScriptTest()
	{
		namespace zs = hs::zone_state;
		zs::LuaScriptRecord r;
		r.package  = "encounter_e";
		r.checksum = 5;
		// not loaded here: nothing to put back or reset
		TEST_ASSERT(zs::DecideUncarriedEncounterScript(false, 0, false, r) == zs::UncarriedScriptAction::kNone);
		TEST_ASSERT(zs::DecideUncarriedEncounterScript(false, 0, true, r) == zs::UncarriedScriptAction::kNone);
		// the encounter is not live here (removed, or the traps section did not carry it): a fresh script
		TEST_ASSERT(zs::DecideUncarriedEncounterScript(true, 5, false, r) == zs::UncarriedScriptAction::kReset);
		// kept here: back to the saved state, as any script
		TEST_ASSERT(zs::DecideUncarriedEncounterScript(true, 5, true, r) == zs::UncarriedScriptAction::kApply);
		TEST_ASSERT(zs::DecideUncarriedEncounterScript(true, 6, true, r) == zs::UncarriedScriptAction::kReset);
		r.refused = {{"function", "upvalue g:x^cb"}};
		TEST_ASSERT(zs::DecideUncarriedEncounterScript(true, 5, true, r) == zs::UncarriedScriptAction::kReset);
	}

	// What AddonHost::ApplyZoneState does with each record (review finding: a refused state enabled an add-on with a
	// stale kept state, and a disabled record made a phantom disabled add-on on a host without it).
	void AddonLoadDecisionTest()
	{
		namespace zs = hs::zone_state;
		zs::AddonRecord r;
		r.name  = "a";
		r.state = "n";
		// equal to what runs: kept
		auto p = zs::DecideAddonLoad(r, &r, true, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kKeep);
		// running, record differs: reloaded with it
		zs::AddonRecord here = r;
		here.errors = 1;
		p = zs::DecideAddonLoad(r, &here, true, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kReload);
		TEST_ASSERT(!p.keep_saved_state && !p.drop_kept_state);
		// not running: enabled with the saved state
		p = zs::DecideAddonLoad(r, nullptr, false, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kEnable);
		TEST_ASSERT(p.keep_saved_state && !p.drop_kept_state);
		// not running, the save refused its state: enabled fresh, a kept state from an earlier Disable dropped
		zs::AddonRecord refused = r;
		refused.state.clear();
		refused.state_refused = "state.cb is a function";
		p = zs::DecideAddonLoad(refused, nullptr, false, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kEnable);
		TEST_ASSERT(!p.keep_saved_state && p.drop_kept_state);
		// saved disabled: disabled here, its state kept
		zs::AddonRecord off = r;
		off.disabled     = true;
		off.disabled_why = "by hand";
		p = zs::DecideAddonLoad(off, nullptr, true, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kDisable);
		TEST_ASSERT(p.keep_saved_state && !p.drop_kept_state);
		p = zs::DecideAddonLoad(off, nullptr, false, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kDisable);
		// saved disabled with no state: an older kept state here is dropped
		off.state.clear();
		p = zs::DecideAddonLoad(off, nullptr, false, true);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kDisable);
		TEST_ASSERT(!p.keep_saved_state && p.drop_kept_state);
		// saved disabled, and this host does not have it: ignored, no phantom disabled add-on
		p = zs::DecideAddonLoad(off, nullptr, false, false);
		TEST_ASSERT(p.action == zs::AddonLoadAction::kIgnore);
	}

	void SchemaTest()
	{
		namespace zs = hs::zone_state;
		const auto *lua = zs::FindSection(zs::kSectionLua);
		TEST_ASSERT(lua != nullptr);
		TEST_ASSERT_EQUALS((int) lua->minor, 1);
		const auto *addons = zs::FindSection(zs::kSectionAddons);
		TEST_ASSERT(addons != nullptr);
		TEST_ASSERT(addons->droppable);
		size_t tags = 0;
		for (const auto &t : zs::kTags) {
			if (t.section == zs::kSectionAddons) {
				++tags;
			}
		}
		TEST_ASSERT_EQUALS(tags, (size_t) 13);
	}
};
