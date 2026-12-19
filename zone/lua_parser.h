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

#include "common/types.h"

#ifdef LUA_EQEMU

#include "common/repositories/bug_reports_repository.h"
#include "zone/lua_mod.h"
#include "zone/quest_interface.h"
#include "zone/quest_parser_collection.h"
#include "zone/zone_config.h"

#include <exception>
#include <list>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <string>

extern const ZoneConfig *Config;

struct lua_State;
class Client;
class NPC;

namespace EQ
{
	class ItemInstance;
}

#include "lua_parser_events.h"
#include "zone/event_bus.h"

struct lua_registered_event;
struct LuaEncounterState;
namespace hs::zone_state {
struct LuaState;
struct LuaScriptRecord;
struct LuaEncounterRecord;
class LuaCapture;
}
namespace luabind {
	namespace adl {
		class object;
	}
}

class LuaParser : public QuestInterface {
public:
	~LuaParser();

	virtual int EventNPC(
		QuestEventID evt,
		NPC* npc,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventGlobalNPC(
		QuestEventID evt,
		NPC* npc,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventPlayer(
		QuestEventID evt,
		Client *client,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventGlobalPlayer(
		QuestEventID evt,
		Client *client,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventItem(
		QuestEventID evt,
		Client *client,
		EQ::ItemInstance *item,
		Mob *mob,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventSpell(
		QuestEventID evt,
		Mob* mob,
		Client *client,
		int32 spell_id,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventEncounter(
		QuestEventID evt,
		std::string encounter_name,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventBot(
		QuestEventID evt,
		Bot *bot,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventGlobalBot(
		QuestEventID evt,
		Bot *bot,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int EventMerc(
		QuestEventID evt,
		Merc* merc,
		Mob* init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers
	);
	virtual int EventGlobalMerc(
		QuestEventID evt,
		Merc* merc,
		Mob* init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers
	);
	virtual int EventZone(
		QuestEventID evt,
		Zone* zone,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers
	);
	virtual int EventGlobalZone(
		QuestEventID evt,
		Zone* zone,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers
	);

	virtual bool HasQuestSub(uint32 npc_id, QuestEventID evt);
	virtual bool HasGlobalQuestSub(QuestEventID evt);
	virtual bool PlayerHasQuestSub(QuestEventID evt);
	virtual bool GlobalPlayerHasQuestSub(QuestEventID evt);
	virtual bool SpellHasQuestSub(int32 spell_id, QuestEventID evt);
	virtual bool ItemHasQuestSub(EQ::ItemInstance *itm, QuestEventID evt);
	virtual bool EncounterHasQuestSub(std::string encounter_name, QuestEventID evt);
	virtual bool HasEncounterSub(const std::string& package_name, QuestEventID evt);
	virtual bool BotHasQuestSub(QuestEventID evt);
	virtual bool GlobalBotHasQuestSub(QuestEventID evt);
	virtual bool MercHasQuestSub(QuestEventID evt);
	virtual bool GlobalMercHasQuestSub(QuestEventID evt);
	virtual bool ZoneHasQuestSub(QuestEventID evt);
	virtual bool GlobalZoneHasQuestSub(QuestEventID evt);

	virtual void LoadNPCScript(std::string filename, int npc_id);
	virtual void LoadGlobalNPCScript(std::string filename);
	virtual void LoadPlayerScript(std::string filename);
	virtual void LoadGlobalPlayerScript(std::string filename);
	virtual void LoadItemScript(std::string filename, EQ::ItemInstance *item);
	virtual void LoadSpellScript(std::string filename, int32 spell_id);
	virtual void LoadEncounterScript(std::string filename, std::string encounter_name);
	virtual void LoadBotScript(std::string filename);
	virtual void LoadGlobalBotScript(std::string filename);
	virtual void LoadMercScript(std::string filename);
	virtual void LoadGlobalMercScript(std::string filename);
	virtual void LoadZoneScript(std::string filename);
	virtual void LoadGlobalZoneScript(std::string filename);

	virtual void AddVar(std::string name, std::string val);
	virtual std::string GetVar(std::string name);
	virtual void Init();
	virtual void ReloadQuests();
	virtual void RemoveEncounter(const std::string &name);
    virtual uint32 GetIdentifier() { return 0xb0712acc; }

	virtual int DispatchEventNPC(
		QuestEventID evt,
		NPC* npc,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int DispatchEventPlayer(
		QuestEventID evt,
		Client *client,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int DispatchEventItem(
		QuestEventID evt,
		Client *client,
		EQ::ItemInstance *item,
		Mob *mob,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int DispatchEventSpell(
		QuestEventID evt,
		Mob* mob,
		Client *client,
		int32 spell_id,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int DispatchEventBot(
		QuestEventID evt,
		Bot *bot,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	virtual int DispatchEventMerc(
		QuestEventID evt,
		Merc* merc,
		Mob* init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers
	);
	virtual int DispatchEventZone(
		QuestEventID evt,
		Zone* zone,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers
	);

	static LuaParser* Instance() {
		thread_local static LuaParser inst; // one quest Lua state per zone thread (H5-3b)
		return &inst;
	}

	// For the add-on host (zone/addon_host.h): the quest bindings (eq.*, the mob classes) in a state of an add-on's
	// own, and a quest event's arguments into the table on top of that state's stack, as a quest gets them.
	void RegisterBindings(lua_State* L) { MapFunctions(L); }
	void PushEventArgs(lua_State* L, const hs::EventArgs& e);

	// This zone's encounters (zone/lua_encounter_state.h; LuaEncounters() returns them). The parser owns them so
	// that their Lua references go before its state closes (H5-3b).
	LuaEncounterState& Encounters() { return *encounters_; }
	// The quest state: nullptr before the first ReloadQuests. For `zone tests:zone-threads`.
	lua_State* State() const { return L; }

	bool HasFunction(std::string function, std::string package_name);

	// The zone state (docs/server/zone-state.md 3.9, 6.2 step 7; slice S5-8; zone/zone_state_lua.cpp): the file-level
	// state of every loaded script (its globals and the upvalues of its functions), and a saved set put back. A script
	// the state names that is not loaded here is loaded first. A script whose file changed (checksum) or whose state
	// was refused is reset: with `reset_in_place` a loaded one is loaded again (#zonestate load); without it
	// (#zonestate verify) it is left as it is. What happened to each script is a line in `notes`.
	void GatherZoneState(hs::zone_state::LuaState &out);
	// S5-19 (zone-state.md 8.2, the "ran" flags): a continuous copy's frame. A script is captured again when its
	// handlers ran since the last frame (every script when `all`, or when quest data changed), when `due` says its
	// rolling refresh is due (any loaded script, cached or not), or when its file changed; every other script with
	// state comes from `cache` (its last capture, which cannot have changed without the script running). `cache` is
	// kept: a script with nothing of its own is dropped from it, one no longer loaded too. The encounters are gathered as GatherZoneState does.
	void GatherZoneStateForCopy(hs::zone_state::LuaState &out, std::map<std::string, hs::zone_state::LuaScriptRecord> &cache,
		bool all, const std::function<bool(const std::string &)> &due);
	// The packages whose handlers ran since the last call (_EventNPC and the other entries, the lua_mods hooks); true
	// when every script counts as run (a reload, the first call)
	bool TakeRan(std::set<std::string> &out);
	void NoteRan(const std::string &package)
	{
		if (!ran_all_) {
			ran_packages_.insert(package);
		}
	}
	void ApplyZoneState(const hs::zone_state::LuaState &in, std::vector<std::string> &notes, bool reset_in_place);
	// S5-9 (zone-state.md 3.9): the encounters are part of it. A loaded encounter is saved with its registrations, each
	// function by its name in the encounter's script (LuaCapture::NameFunction); its script's state is a script record
	// like any. At a load each encounter of the state (its entity carried by the traps section) gets its script loaded
	// without event_encounter_load, its state put back and its registrations replaced by the saved ones; one that does
	// not carry (a registration refused, the script changed, a function not found) is removed when the load made it,
	// and left as it is otherwise.

	//Mod Extensions
	void MeleeMitigation(Mob *self, Mob *attacker, DamageHitInfo &hit, ExtraAttackOptions *opts, bool &ignoreDefault);
	void ApplyDamageTable(Mob *self, DamageHitInfo &hit, bool &ignoreDefault);
	bool AvoidDamage(Mob *self, Mob *other, DamageHitInfo &hit, bool &ignoreDefault);
	bool CheckHitChance(Mob *self, Mob* other, DamageHitInfo &hit, bool &ignoreDefault);
	void TryCriticalHit(Mob *self, Mob *defender, DamageHitInfo &hit, ExtraAttackOptions *opts, bool &ignoreDefault);
	void CommonOutgoingHitSuccess(Mob *self, Mob* other, DamageHitInfo &hit, ExtraAttackOptions *opts, bool &ignoreDefault);
	uint32 GetRequiredAAExperience(Client *self, bool &ignoreDefault);
	uint32 GetEXPForLevel(Client *self, uint16 level, bool &ignoreDefault);
	uint64 GetExperienceForKill(Client *self, Mob *against, bool &ignoreDefault);
	int64 CalcSpellEffectValue_formula(Mob *self, uint32 formula, int64 base_value, int64 max_value, int caster_level, int32 spell_id, int ticsremaining, bool &ignoreDefault);
	int32 UpdatePersonalFaction(Mob *self, int32 npc_value, int32 faction_id, int32 current_value, int32 temp, int32 this_faction_min, int32 this_faction_max, bool &ignore_default);
	void RegisterBug(Client *self, BaseBugReportsRepository::BugReports bug, bool &ignore_default);
	int64 CommonDamage(Mob *self, Mob* attacker, int64 value, int32 spell_id, int skill_used, bool avoidable, int8 buff_slot, bool buff_tic, int special, bool &ignore_default);
	uint64 HealDamage(Mob *self, Mob* caster, uint64 value, int32 spell_id, bool &ignore_default);
	uint64 SetEXP(Mob *self, ExpSource exp_source, uint64 current_exp, uint64 set_exp, bool is_rezz_exp, bool &ignore_default);
	uint64 SetAAEXP(Mob *self, ExpSource exp_source, uint64 current_aa_exp, uint64 set_aa_exp, bool is_rezz_exp, bool &ignore_default);
	bool IsImmuneToSpell(Mob *self, Mob* caster, int32 spell_id, bool &ignore_default);
private:
	LuaParser();
	LuaParser(const LuaParser&);
	LuaParser& operator=(const LuaParser&);

	int _EventNPC(
		std::string package_name,
		QuestEventID evt,
		NPC* npc,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers,
		luabind::adl::object *l_func = nullptr
	);
	int _EventPlayer(
		std::string package_name,
		QuestEventID evt,
		Client *client,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers,
		luabind::adl::object *l_func = nullptr
	);
	int _EventItem(
		std::string package_name,
		QuestEventID evt,
		Client *client,
		EQ::ItemInstance *item,
		Mob *mob,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers,
		luabind::adl::object *l_func = nullptr
	);
	int _EventSpell(
		std::string package_name,
		QuestEventID evt,
		Mob* mob,
		Client *client,
		int32 spell_id,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers,
		luabind::adl::object *l_func = nullptr
	);
	int _EventEncounter(
		std::string package_name,
		QuestEventID evt,
		std::string encounter_name,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers
	);
	int _EventBot(
		std::string package_name,
		QuestEventID evt,
		Bot *bot,
		Mob *init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any> *extra_pointers,
		luabind::adl::object *l_func = nullptr
	);
	int _EventMerc(
		std::string package_name,
		QuestEventID evt,
		Merc* merc,
		Mob* init,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers,
		luabind::adl::object* l_func = nullptr
	);
	int _EventZone(
		std::string package_name,
		QuestEventID evt,
		Zone* zone,
		std::string data,
		uint32 extra_data,
		std::vector<std::any>* extra_pointers,
		luabind::adl::object* l_func = nullptr
	);

	void LoadScript(std::string filename, std::string package_name);
	// ApplyZoneState's step for one encounter; false with `why` when it does not carry (nothing changed then, except
	// a script loaded or loaded again).
	bool SetUpEncounter(const hs::zone_state::LuaEncounterRecord &r, const hs::zone_state::LuaScriptRecord *script,
		bool reset_in_place, hs::zone_state::LuaCapture &cap, std::vector<std::string> &notes, std::string &why);
	void MapFunctions(lua_State *L);
	QuestEventID ConvertLuaEvent(QuestEventID evt);

	std::map<std::string, std::string> vars_;
	std::map<std::string, bool> loaded_;
	// Each loaded package's file and the checksum of its bytes (S5-8: a state names them).
	struct ScriptFile {
		std::string filename;
		uint64      checksum = 0;
		bool        mod = false; // a lua_mods script (its hooks hold its functions: never reset in place)
	};
	std::map<std::string, ScriptFile> script_files_;
	// #zonestate load resetting a loaded script (S5-8): loads it again, only when its file reads as it did when this
	// zone loaded it (a newer file is #reloadquests' to load). When the load fails, the script that was running is put
	// back as it was. False with `why_not` when it was not reset.
	bool ReloadForZoneState(const std::string &package, std::string &why_not);
	std::vector<LuaMod> mods_;
	std::unique_ptr<LuaEncounterState> encounters_; // released before L closes (~LuaParser)
	// S5-19: the packages whose handlers ran since TakeRan (ran_all_: all of them)
	std::set<std::string> ran_packages_;
	bool                  ran_all_ = true;
	uint64                quest_data_seen_ = 0; // ZoneQuests::Changes() at the last copy frame
	void GatherEncounters(hs::zone_state::LuaState &out, hs::zone_state::LuaCapture &cap);
	lua_State *L;

	NPCArgumentHandler       NPCArgumentDispatch[_LargestEventID];
	PlayerArgumentHandler    PlayerArgumentDispatch[_LargestEventID];
	ItemArgumentHandler      ItemArgumentDispatch[_LargestEventID];
	SpellArgumentHandler     SpellArgumentDispatch[_LargestEventID];
	EncounterArgumentHandler EncounterArgumentDispatch[_LargestEventID];
	BotArgumentHandler       BotArgumentDispatch[_LargestEventID];
	ZoneArgumentHandler      ZoneArgumentDispatch[_LargestEventID];
};

#endif // LUA_EQEMU
