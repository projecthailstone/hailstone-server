// The quest scripts' file-level state in the zone state (docs/server/zone-state.md 3.9, 5.2 section 19, 6.2 step
// 7; slice S5-8). The capture is zone/zone_state_lua_capture.h; the records common/zone_state/lua_records.h. This file
// gives the capture the zone's quest objects and runs it over the scripts LuaParser loaded. Everything runs on the
// zone thread, at a tick boundary.

#ifdef LUA_EQEMU

#include "zone/lua_parser.h"
#include "zone/quest_data.h"

#include "zone/encounter.h"
#include "zone/lua_encounter_state.h"
#include "zone/zone_state.h"

#include "common/eqemu_logsys.h"
#include "common/zone_state/lua_records.h"
#include "zone/bot.h"
#include "zone/client.h"
#include "zone/corpse.h"
#include "zone/entity.h"
#include "zone/lua_bot.h"
#include "zone/lua_client.h"
#include "zone/lua_corpse.h"
#include "zone/lua_entity.h"
#include "zone/lua_entity_list.h"
#include "zone/lua_merc.h"
#include "zone/lua_mob.h"
#include "zone/lua_npc.h"
#include "zone/merc.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/zone_state_lua_capture.h"

#include "lua.hpp"
#include "luabind/luabind.hpp"
#include "luabind/object.hpp"

#include <cstring>
#include <iterator>
#include <memory>
#include <set>
#include <unordered_map>
#include <vector>

#include "zone/zone_globals.h"

namespace {

namespace zs = hs::zone_state;

// The entities a quest object can name now: by address (a script's object may point at a mob that is gone: never
// read through it unless it is here) and by uid.
struct LiveEntities {
	std::unordered_map<const void *, Entity *> by_ptr;
	std::unordered_map<uint64, Entity *>       by_uid;

	bool indexed = false;

	// Most copy frames contain no Lua entity references. Build the indexes once on first use.
	void Index()
	{
		if (indexed) {
			return;
		}
		indexed = true;
		for (const auto &[id, m] : entity_list.GetMobList()) {
			if (m) {
				Add(m);
			}
		}
		for (const auto &[id, c] : entity_list.GetCorpseList()) {
			if (c) {
				Add(c);
			}
		}
	}

	void Add(Entity *e)
	{
		by_ptr[static_cast<const void *>(e)] = e;
		if (e->GetUid()) {
			by_uid[e->GetUid()] = e;
		}
	}
};

bool ClassOf(const char *name, zs::LuaObjectClass &out)
{
	static const std::pair<const char *, zs::LuaObjectClass> kClasses[] = {
		{"Mob", zs::LuaObjectClass::kMob},       {"Client", zs::LuaObjectClass::kClient},
		{"NPC", zs::LuaObjectClass::kNpc},       {"Corpse", zs::LuaObjectClass::kCorpse},
		{"Bot", zs::LuaObjectClass::kBot},       {"Merc", zs::LuaObjectClass::kMerc},
		{"EntityList", zs::LuaObjectClass::kEntityList},
	};
	for (const auto &[n, c] : kClasses) {
		if (std::strcmp(n, name) == 0) {
			out = c;
			return true;
		}
	}
	return false;
}

// Whether `e` can stand for an object of class `c` (a saved NPC object must come back as an NPC).
bool Fits(Entity *e, zs::LuaObjectClass c)
{
	switch (c) {
		case zs::LuaObjectClass::kMob: return e->IsMob();
		case zs::LuaObjectClass::kClient: return e->IsClient();
		case zs::LuaObjectClass::kNpc: return e->IsNPC();
		case zs::LuaObjectClass::kCorpse: return e->IsCorpse();
		case zs::LuaObjectClass::kBot: return e->IsBot();
		case zs::LuaObjectClass::kMerc: return e->IsMerc();
		case zs::LuaObjectClass::kEntityList: return false;
	}
	return false;
}

void PushObject(lua_State *L, zs::LuaObjectClass c, Entity *e)
{
	switch (c) {
		case zs::LuaObjectClass::kMob: luabind::object(L, Lua_Mob(e ? e->CastToMob() : nullptr)).push(L); return;
		case zs::LuaObjectClass::kClient:
			luabind::object(L, Lua_Client(e ? e->CastToClient() : nullptr)).push(L);
			return;
		case zs::LuaObjectClass::kNpc: luabind::object(L, Lua_NPC(e ? e->CastToNPC() : nullptr)).push(L); return;
		case zs::LuaObjectClass::kCorpse:
			luabind::object(L, Lua_Corpse(e ? e->CastToCorpse() : nullptr)).push(L);
			return;
		case zs::LuaObjectClass::kBot: luabind::object(L, Lua_Bot(e ? e->CastToBot() : nullptr)).push(L); return;
		case zs::LuaObjectClass::kMerc: luabind::object(L, Lua_Merc(e ? e->CastToMerc() : nullptr)).push(L); return;
		case zs::LuaObjectClass::kEntityList: luabind::object(L, Lua_EntityList(&entity_list)).push(L); return;
	}
	lua_pushnil(L);
}

zs::LuaObjectHooks MakeHooks(std::shared_ptr<LiveEntities> live)
{
	zs::LuaObjectHooks h;
	h.to_ref = [live](lua_State *L, int index, zs::LuaObjectRef &out, std::string &what) -> bool {
		luabind::detail::object_rep *rep = luabind::detail::get_instance(L, index);
		if (!rep || !rep->crep()) {
			what = "userdata";
			return false;
		}
		what = rep->crep()->name() ? rep->crep()->name() : "userdata";
		if (!ClassOf(what.c_str(), out.cls)) {
			return false;
		}
		if (out.cls == zs::LuaObjectClass::kEntityList) {
			out.entity_id = 0; // the zone's one entity list: nothing to name
			out.uid = 0;
			out.character_id = 0;
			return true;
		}
		luabind::object o(luabind::from_stack(L, index));
		auto ent = luabind::object_cast_nothrow<Lua_Entity>(o);
		if (!ent) {
			return false;
		}
		const void *p = static_cast<const void *>(ent->GetLuaPtrData());
		live->Index();
		auto it = p ? live->by_ptr.find(p) : live->by_ptr.end();
		if (it == live->by_ptr.end()) {
			// a null object, or one whose mob is gone: carried as a null object of its class (zone-state.md 16.9)
			out.entity_id = 0;
			out.uid = 0;
			out.character_id = 0;
			return true;
		}
		Entity *e = it->second;
		out.entity_id    = e->GetID();
		out.uid          = e->GetUid();
		out.character_id = e->IsClient() ? e->CastToClient()->CharacterID() : 0;
		return true;
	};
	h.push = [live](lua_State *L, const zs::LuaObjectRef &r) -> bool {
		if (r.cls == zs::LuaObjectClass::kEntityList || (r.uid == 0 && r.character_id == 0)) {
			PushObject(L, r.cls, nullptr);
			return true;
		}
		Entity *e = nullptr;
		live->Index();
		if (auto it = live->by_uid.find(r.uid); r.uid && it != live->by_uid.end()) {
			e = it->second;
		} else if (r.character_id) {
			e = entity_list.GetClientByCharID(r.character_id);
		}
		if (!e || !Fits(e, r.cls)) {
			lua_pushnil(L);
			return false;
		}
		PushObject(L, r.cls, e);
		return true;
	};
	return h;
}

bool IsEncounterPackage(const std::string &package)
{
	return package.rfind("encounter_", 0) == 0;
}

// The encounter an encounter script package belongs to ("encounter_omm" -> "omm").
std::string EncounterOf(const std::string &package)
{
	return package.substr(std::char_traits<char>::length("encounter_"));
}

void LogRefusals(const zs::LuaScriptRecord &r)
{
	for (const auto &x : r.refused) {
		LogInfo("zonestate: lua [{}] refused [{}] at [{}]", r.package, x.cause, x.where);
	}
}

} // namespace

void LuaParser::GatherZoneState(zs::LuaState &out)
{
	out = zs::LuaState{};
	if (!L) {
		return;
	}
	zs::LuaCapture cap(L, MakeHooks(std::make_shared<LiveEntities>()));
	for (const auto &[package, file] : script_files_) {
		if (!loaded_.count(package)) {
			continue;
		}
		zs::LuaScriptRecord r;
		r.package  = package;
		r.filename = file.filename;
		r.checksum = file.checksum;
		cap.Capture(package, r);
		if (r.entries.empty() && r.refused.empty()) {
			continue; // nothing of its own: a load runs the chunk and has it all
		}
		for (const auto &x : r.refused) {
			LogDebug("zonestate: lua [{}] refused [{}] at [{}]", package, x.cause, x.where);
		}
		out.scripts[package] = std::move(r);
	}

	GatherEncounters(out, cap);
}

void LuaParser::GatherEncounters(zs::LuaState &out, zs::LuaCapture &cap)
{
	// S5-9: every loaded encounter with its registrations, each function by its name in the encounter's script.
	auto &st = *encounters_;
	for (const auto &[name, loaded] : st.loaded) {
		if (!loaded) {
			continue;
		}
		zs::LuaEncounterRecord e;
		e.name = name;
		const std::string package = zs::LuaEncounterPackage(name);
		if (auto f = script_files_.find(package); f != script_files_.end() && loaded_.count(package)) {
			e.filename = f->second.filename;
			e.checksum = f->second.checksum;
		}
		for (const auto &[target, list] : st.events_registered) {
			uint32 position = 0; // the index in the target's list, every encounter's entries counted
			for (const auto &ev : list) {
				const uint32 here = position++;
				if (ev.encounter_name != name) {
					continue;
				}
				ev.lua_reference.push(L);
				std::string fn, cause;
				if (cap.NameFunction(package, -1, fn, cause)) {
					e.registrations.push_back(zs::LuaRegistration{target, static_cast<uint32>(ev.event_id), fn, here});
				} else {
					e.refused.push_back(zs::LuaRefusal{cause, fmt::format("register {} event {}", target,
						static_cast<int>(ev.event_id))});
				}
				lua_pop(L, 1);
			}
		}
		if (!e.refused.empty()) {
			e.registrations.clear();
			for (const auto &x : e.refused) {
				LogDebug("zonestate: lua encounter [{}] refused [{}] at [{}]", name, x.cause, x.where);
			}
		}
		out.encounters[name] = std::move(e);
	}
}

bool LuaParser::TakeRan(std::set<std::string> &out)
{
	out.clear();
	out.swap(ran_packages_);
	const bool all = ran_all_;
	ran_all_ = false;
	return all;
}

void LuaParser::GatherZoneStateForCopy(zs::LuaState &out, std::map<std::string, zs::LuaScriptRecord> &cache, bool all,
	const std::function<bool(const std::string &)> &due)
{
	out = zs::LuaState{};
	if (!L) {
		cache.clear();
		return;
	}
	std::set<std::string> ran;
	all = TakeRan(ran) || all;
	// quest data loaded or swapped into the packages' tables since the last frame: every script again
	const uint64 quest_data = hs::quests::data::ZoneQuests::Instance().Changes();
	if (quest_data != quest_data_seen_) {
		quest_data_seen_ = quest_data;
		all              = true;
	}
	std::unique_ptr<zs::LuaCapture> cap; // made when a script is captured
	auto capture = [&]() -> zs::LuaCapture & {
		if (!cap) {
			cap = std::make_unique<zs::LuaCapture>(L, MakeHooks(std::make_shared<LiveEntities>()));
		}
		return *cap;
	};
	for (auto it = cache.begin(); it != cache.end();) {
		it = loaded_.count(it->first) ? std::next(it) : cache.erase(it);
	}
	for (const auto &[package, file] : script_files_) {
		if (!loaded_.count(package)) {
			continue;
		}
		// due: the rolling refresh reaches every loaded script, cached or not (one whose state changed outside the
		// noted entries is captured within RefreshSeconds)
		auto cached = cache.find(package);
		const bool again = all || ran.count(package) || (due && due(package)) ||
			(cached != cache.end() && cached->second.checksum != file.checksum);
		if (!again) {
			continue;
		}
		zs::LuaScriptRecord r;
		r.package  = package;
		r.filename = file.filename;
		r.checksum = file.checksum;
		capture().Capture(package, r);
		if (r.entries.empty() && r.refused.empty()) {
			cache.erase(package);
			continue;
		}
		cache[package] = std::move(r);
	}
	for (const auto &[package, r] : cache) {
		out.scripts[package] = r;
	}
	for (const auto &[name, loaded] : encounters_->loaded) {
		if (loaded) {
			GatherEncounters(out, capture());
			break;
		}
	}
}

bool LuaParser::SetUpEncounter(const zs::LuaEncounterRecord &r, const zs::LuaScriptRecord *script, bool reset_in_place,
	zs::LuaCapture &cap, std::vector<std::string> &notes, std::string &why)
{
	const std::string package = zs::LuaEncounterPackage(r.name);
	if (!r.refused.empty()) {
		zs::DecideEncounterLoad(false, 0, r, script, why);
		return false;
	}
	bool fresh = false;
	if (!r.filename.empty() && !loaded_.count(package)) {
		LoadScript(r.filename, package); // its chunk only: event_encounter_load does not run (rule 6)
		fresh = true;
	}
	const auto f = script_files_.find(package);
	const bool loaded_here = f != script_files_.end() && loaded_.count(package);
	if (zs::DecideEncounterLoad(loaded_here, loaded_here ? f->second.checksum : 0, r, script, why) !=
		zs::LuaLoadAction::kApply) {
		return false;
	}

	// The script's state: a record puts it back below; with none, the script had nothing of its own at the save, so a
	// loaded one that has some now is loaded again first (in place only; its functions are named again below).
	if (!script && loaded_here && !fresh && reset_in_place) {
		zs::LuaScriptRecord now;
		now.package = package;
		cap.Capture(package, now);
		if (!now.entries.empty() || !now.refused.empty()) {
			std::string why_not;
			if (!ReloadForZoneState(package, why_not)) {
				why = "its script, with state of its own now, does not load again: " + why_not;
				return false;
			}
			notes.push_back(fmt::format("lua {}: not in the saved state, state of its own now; reset (loaded again)",
				package));
		}
	}

	// Every function first, so nothing changes when one is not here.
	std::vector<luabind::adl::object> fns;
	fns.reserve(r.registrations.size());
	for (const auto &g : r.registrations) {
		std::string error;
		if (!cap.PushFunction(package, g.function, error)) {
			why = fmt::format("its registration on {} event {} names {}, which is not here ({})", g.target, g.event,
				zs::DescribeLuaValue(g.function), error);
			return false;
		}
		fns.emplace_back(luabind::from_stack(L, -1));
		lua_pop(L, 1);
	}
	if (script) {
		zs::LuaApplyStats stats;
		std::string error;
		if (!cap.Apply(*script, stats, error)) {
			why = "its script's state does not apply (" + error + ")";
			return false;
		}
	}

	// The registrations: the encounter's own replaced by the saved ones, each at the end of its list.
	auto &st = *encounters_;
	for (auto it = st.events_registered.begin(); it != st.events_registered.end();) {
		it->second.remove_if([&](const lua_registered_event &ev) { return ev.encounter_name == r.name; });
		it = it->second.empty() ? st.events_registered.erase(it) : std::next(it);
	}
	for (size_t i = 0; i < r.registrations.size(); ++i) {
		lua_registered_event ev;
		ev.encounter_name = r.name;
		ev.lua_reference  = fns[i];
		ev.event_id       = static_cast<QuestEventID>(r.registrations[i].event);
		st.events_registered[r.registrations[i].target].push_back(ev);
	}
	return true;
}

void LuaParser::ApplyZoneState(const zs::LuaState &in, std::vector<std::string> &notes, bool reset_in_place)
{
	if (!L) {
		notes.push_back("lua: no quest state here");
		return;
	}
	auto &st = *encounters_;
	// An encounter script whose encounter is live here: its registrations hold its functions.
	auto live_encounter = [&](const std::string &package) {
		return IsEncounterPackage(package) && st.loaded.count(EncounterOf(package)) > 0;
	};
	// A loaded script whose saved state is not put back: loaded again (with reset_in_place), as #reloadquests would.
	// False only when it should have been loaded again and was not (it goes on as it was; the note says why).
	auto reset = [&](const std::string &package, const ScriptFile &file, const std::string &why) -> bool {
		if (!reset_in_place) {
			notes.push_back(fmt::format("lua {}: {}; left as it is here", package, why));
			return true;
		}
		if (file.mod || live_encounter(package)) {
			notes.push_back(fmt::format("lua {}: {}; kept as it is here (its hooks or registrations hold its functions)",
				package, why));
			return true;
		}
		std::string why_not;
		if (!ReloadForZoneState(package, why_not)) {
			LogInfo("zonestate: lua [{}] not reset: [{}]", package, why_not);
			notes.push_back(fmt::format("lua {}: {}; not reset, kept as it is here: {}", package, why, why_not));
			return false;
		}
		notes.push_back(fmt::format("lua {}: {}; reset (loaded again)", package, why));
		return true;
	};

	size_t carried = 0, reset_n = 0, failed = 0;
	auto live = std::make_shared<LiveEntities>();
	live->Index(); // keep the restore-time snapshot across script execution
	// One script's record: put back, or the script reset when the record says so.
	auto apply_script = [&](const std::string &package, const zs::LuaScriptRecord &r) {
		auto it = script_files_.find(package);
		const bool fresh = it == script_files_.end() || !loaded_.count(package);
		if (fresh) {
			LoadScript(r.filename, package); // a load into a zone that has not run the script yet
			it = script_files_.find(package);
			if (it == script_files_.end() || !loaded_.count(package)) {
				notes.push_back(fmt::format("lua {}: {} does not load here; its state is dropped", package, r.filename));
				++failed;
				return;
			}
		}
		const zs::LuaLoadAction action = zs::DecideLuaLoad(it->second.checksum, r);
		if (action != zs::LuaLoadAction::kApply) {
			const std::string why = action == zs::LuaLoadAction::kResetChanged ? "the script changed since the save"
				: fmt::format("its state was not captured ({} value(s) refused, first {} at {})", r.refused.size(),
					r.refused.front().cause, r.refused.front().where);
			LogInfo("zonestate: lua [{}] reset: [{}]", package, why);
			if (action == zs::LuaLoadAction::kResetRefused) {
				LogRefusals(r); // 4.14: every value that was not captured, with its cause
			}
			if (fresh) {
				notes.push_back(fmt::format("lua {}: {}; reset (loaded fresh)", package, why));
				++reset_n;
			} else if (reset(package, it->second, why)) {
				++reset_n;
			} else {
				++failed;
			}
			return;
		}

		zs::LuaCapture cap(L, MakeHooks(live));
		zs::LuaApplyStats stats;
		std::string error;
		if (!cap.Apply(r, stats, error)) {
			LogInfo("zonestate: lua [{}] not carried: [{}]", package, error);
			reset(package, it->second, "its state does not apply (" + error + ")");
			++failed;
			return;
		}
		++carried;
		if (stats.objects_gone || stats.cleared) {
			notes.push_back(fmt::format("lua {}: {} global(s), {} upvalue(s); {} global(s) removed, {} quest object(s) "
				"gone (nil)", package, stats.globals, stats.upvalues, stats.cleared, stats.objects_gone));
		}
	};
	for (const auto &[package, r] : in.scripts) {
		if (IsEncounterPackage(package) && in.encounters.count(EncounterOf(package))) {
			continue; // with its encounter, below
		}
		apply_script(package, r);
	}
	// The script of an encounter that did not carry, when the state has its own state: not left with whatever locals
	// it has here (S5-8: a load in place puts every script back to the saved state or resets it).
	auto uncarried_script = [&](const std::string &name) {
		const std::string package = zs::LuaEncounterPackage(name);
		const auto sit = in.scripts.find(package);
		if (sit == in.scripts.end()) {
			return; // nothing of its own at the save: the reset_in_place pass below sees to it
		}
		const auto fit = script_files_.find(package);
		const bool loaded_here = fit != script_files_.end() && loaded_.count(package);
		switch (zs::DecideUncarriedEncounterScript(loaded_here, loaded_here ? fit->second.checksum : 0,
			st.loaded.count(name) > 0, sit->second)) {
		case zs::UncarriedScriptAction::kNone:
			break;
		case zs::UncarriedScriptAction::kApply:
			apply_script(package, sit->second);
			break;
		case zs::UncarriedScriptAction::kReset: {
			const ScriptFile file = fit->second;
			if (reset(package, file, "its encounter did not carry")) {
				++reset_n;
			} else {
				++failed;
			}
			break;
		}
		}
	};

	// The encounters (S5-9): each loaded one of the state gets its script's state and its registrations back; one
	// that does not carry is removed when the load made it (the script loads it again when its trigger fires) and
	// left as it is otherwise.
	size_t enc_carried = 0, enc_failed = 0;
	std::set<std::string> enc_set_up;
	{
		zs::LuaCapture cap(L, MakeHooks(live));
		for (const auto &[name, r] : in.encounters) {
			const bool made = st.made_by_load.erase(name) > 0;
			auto eit = st.encounters.find(name);
			Encounter *enc = eit != st.encounters.end() ? eit->second : nullptr;
			if (!enc || !st.loaded.count(name)) {
				notes.push_back(fmt::format("encounter {}: no encounter entity here (the traps section did not carry "
					"it); its Lua side is dropped", name));
				++enc_failed;
				uncarried_script(name);
				continue;
			}
			const auto sit = in.scripts.find(zs::LuaEncounterPackage(name));
			std::string why;
			if (SetUpEncounter(r, sit != in.scripts.end() ? &sit->second : nullptr, reset_in_place, cap, notes, why)) {
				++enc_carried;
				enc_set_up.insert(name);
				continue;
			}
			++enc_failed;
			LogInfo("zonestate: lua encounter [{}] not carried: [{}]", name, why);
			for (const auto &x : r.refused) {
				LogInfo("zonestate: lua encounter [{}] refused [{}] at [{}]", name, x.cause, x.where);
			}
			if (sit != in.scripts.end()) {
				LogRefusals(sit->second);
			}
			if (made) {
				hs::zone_state::ZoneAccess::RemoveEncounterQuietly(enc);
				notes.push_back(fmt::format("encounter {} of the state is not made: {}; the script loads it again", name,
					why));
			} else {
				notes.push_back(fmt::format("encounter {}: {}; kept as it is here", name, why));
			}
			uncarried_script(name);
		}
	}
	// Encounters that share a target dispatch in their saved order again (SetUpEncounter put each one's at the end).
	if (!enc_set_up.empty()) {
		for (auto &[target, list] : st.events_registered) {
			std::vector<std::string> names;
			names.reserve(list.size());
			for (const auto &ev : list) {
				names.push_back(ev.encounter_name);
			}
			const std::vector<size_t> order = zs::LoadedRegistrationOrder(target, names, in.encounters, enc_set_up);
			std::vector<lua_registered_event> entries(std::make_move_iterator(list.begin()),
				std::make_move_iterator(list.end()));
			list.clear();
			for (size_t i : order) {
				list.push_back(std::move(entries[i]));
			}
		}
	}
	// Encounters the entity load made that the state's Lua section does not name (a state from before S5-9, or with
	// the section dropped): not made after all.
	for (const std::string name : std::vector<std::string>(st.made_by_load.begin(), st.made_by_load.end())) {
		auto eit = st.encounters.find(name);
		if (eit != st.encounters.end()) {
			hs::zone_state::ZoneAccess::RemoveEncounterQuietly(eit->second);
		}
		notes.push_back(fmt::format("encounter {} of the state is not made: the state carries no Lua side for it; the "
			"script loads it again", name));
		++enc_failed;
	}
	st.made_by_load.clear();

	// A load in place goes back to the saved state for every script: one the record does not name had nothing of its
	// own at the save (or was not loaded yet), so one that has some now is loaded again.
	if (reset_in_place) {
		std::vector<std::string> unnamed;
		{
			zs::LuaCapture cap(L, MakeHooks(live));
			for (const auto &[package, file] : script_files_) {
				if (in.scripts.count(package) || !loaded_.count(package) || file.mod || live_encounter(package)) {
					continue;
				}
				zs::LuaScriptRecord now;
				now.package = package;
				cap.Capture(package, now);
				if (!now.entries.empty() || !now.refused.empty()) {
					unnamed.push_back(package);
				}
			}
		}
		for (const auto &package : unnamed) {
			auto it = script_files_.find(package);
			if (it == script_files_.end()) {
				continue;
			}
			const ScriptFile file = it->second;
			if (reset(package, file, "not in the saved state, state of its own now")) {
				++reset_n;
			} else {
				++failed;
			}
		}
	}
	LogInfo("zonestate: lua state loaded: [{}] script(s) carried, [{}] reset, [{}] failed; [{}] encounter(s) carried, "
		"[{}] not", carried, reset_n, failed, enc_carried, enc_failed);
}

#endif // LUA_EQEMU
