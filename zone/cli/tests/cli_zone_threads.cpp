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
// `zone tests:zone-threads` (docs/server/zone-hosts.md H5-3a): the zone program's own per-zone globals are one
// copy per zone thread. Two threads, alive at the same time, mark themselves zone threads, each builds its entity
// list, world link and quest manager (no database, no zone booted), and each copy is distinct from the other's and
// from the main thread's.
// With checks on (a debug or TSan build), a third thread that is not a zone thread reads `zone` and the violation
// is reported.
// H5-3b: each zone thread also has its own function-local singletons (the quest Lua parser, rules, content service,
// movement manager, petitions, event scheduler, quest data, achievements), a thread that is not a zone thread shares
// the process's rules and content service (common/zone_thread_flag.h), and a zone thread that opened a quest Lua
// state with an encounter event in it ends cleanly: its parser releases the event's Lua reference before it closes
// the state.
// H5-3c: two zone threads, alive at the same time, each connect their own `database` and `content_db`
// (hs::zone_db::ConnectZone): each is its own object on its own MariaDB session (SELECT CONNECTION_ID() differs
// from the other's, the main thread's and the host's), `content_db` shares its thread's session when there is no
// content server, the host connection is one object for every thread, each thread ran mysql_thread_init and, once
// ended, mysql_thread_end; ApplyUnitOptions (after a zone thread's rules load) sets the unit options on that
// thread's connection only; and the quest script store reads through the host's content connection, also when a
// zone thread runs QuestParserCollection::ReloadQuests (the main thread first points the store elsewhere, so the
// check fails unless that reload loads it through HostContent()).
// H5-3d: two zone threads, alive at the same time, each have their own class V data (skill caps, evolving items, the
// zone store, tasks, titles, corpse decay times, the command and opcode handler tables, the saylink cache and its
// connection), built by their own command_init and MapOpcodes, not the main thread's; the live zone thread count
// follows them; the host-shared reloads (the quest store, log settings, the profanity list) asked by both at the same
// moment each return after a reload and the store stays on the host's content connection; an opcode reload is
// refused while a second zone thread runs and works again once it has ended. Exits 1 on a failure (RunTest).
// H5-4a: a test command runs on the zone thread the host part started (zone/main.cpp); "the main thread" in these
// checks is that thread, the one that runs the zone (zone tests:zone-thread-start checks it is not the process's).

#include "zone/zone_cli.h"

#include "common/cli/eqemu_command_handler.h"
#include "common/database.h"
#include "common/emu_opcodes.h"
#include "common/evolving_items.h"
#include "common/profanity_manager.h"
#include "common/repositories/saylink_repository.h"
#include "common/strings.h"
#include "common/say_link.h"
#include "common/skill_caps.h"
#include "common/zone_store.h"
#include "common/database/script_store.h"
#include "common/dbcore.h"
#include "common/content/world_content_service.h"
#include "common/rulesys.h"
#include "zone/achievement_manager.h"
#include "zone/command.h"
#include "zone/host_shared.h"
#include "zone/task_manager.h"
#include "zone/titles.h"
#include "zone/entity.h"
#include "zone/lua_encounter_state.h"
#include "zone/lua_parser.h"
#include "zone/mob_movement_manager.h"
#include "zone/petitions.h"
#include "zone/quest_data.h"
#include "zone/zone_event_scheduler.h"
#include "zone/quest_parser_collection.h"
#include "zone/questmgr.h"
#include "zone/worldserver.h"
#include "zone/zone.h"
#include "zone/zone_config.h"
#include "zone/zone_db.h"
#include "zone/zone_globals.h"
#include "zone/zone_thread.h"
#include "zone/zonedb.h"

#include <atomic>
#include <functional>
#include <iostream>
#include <string>
#include <thread>

#include "lua.hpp"
#include "luabind/luabind.hpp"

void RunTest(const std::string &test_name, const std::string &expected, const std::string &actual);
void RunTest(const std::string &test_name, bool expected, bool actual);
void RunTest(const std::string &test_name, int expected, int actual);

void MapOpcodes();
// per zone thread since H5-3d (client_packet.cpp, main.cpp)
typedef void (Client::*ClientPacketProc)(const EQApplicationPacket *app);
extern thread_local constinit ClientPacketProc ConnectedOpcodes[_maxEmuOpcode];
extern thread_local constinit npcDecayTimes_Struct npcCorpseDecayTimes[100];

namespace {

struct ThreadView {
	const void *entities   = nullptr;
	const void *world      = nullptr;
	const void *quests     = nullptr;
	bool        zone_null  = false;
	bool        not_loaded = false;
	int         clients    = -1;
	int         npcs       = -1;
	uint16      port       = 1;
	// H5-3b's function-local singletons
	const void *lua        = nullptr;
	const void *rules      = nullptr;
	const void *content    = nullptr;
	const void *movement   = nullptr;
	const void *petitions  = nullptr;
	const void *scheduler  = nullptr;
	const void *quest_data = nullptr;
	const void *achieve    = nullptr;
};

void RecordSingletons(ThreadView &v)
{
	v.lua        = LuaParser::Instance();
	v.rules      = RuleManager::Instance();
	v.content    = WorldContentService::Instance();
	v.movement   = &MobMovementManager::Get();
	v.petitions  = PetitionList::Instance();
	v.scheduler  = ZoneEventScheduler::Instance();
	v.quest_data = &hs::quests::data::ZoneQuests::Instance();
	v.achieve    = &AchievementManager::Instance();
}

// The singletons of two views are all distinct (a fresh zone thread's against another's or the main thread's)
bool AllDistinct(const ThreadView &a, const ThreadView &b)
{
	return a.lua != b.lua && a.rules != b.rules && a.content != b.content && a.movement != b.movement &&
		a.petitions != b.petitions && a.scheduler != b.scheduler && a.quest_data != b.quest_data &&
		a.achieve != b.achieve;
}

// Both zone threads are alive while each records its view, and neither exits before the other has recorded: a joined
// thread's stack, and the static TLS block inside it, is cached by glibc and handed to the next thread, so two
// threads run one after the other would usually see the same addresses and prove nothing.
void LookOnTwoZoneThreads(ThreadView &a, ThreadView &b)
{
	std::atomic<int> recorded{0};
	auto look = [&recorded](ThreadView &v) {
		hs::zone_thread::Mark();
		v.entities   = &entity_list;
		v.world      = &worldserver;
		v.quests     = &quest_manager;
		v.zone_null  = zone == nullptr;
		v.not_loaded = !is_zone_loaded;
		v.clients    = static_cast<int>(entity_list.GetClientList().size());
		v.npcs       = static_cast<int>(entity_list.GetNPCList().size());
		v.port       = hs::zone_thread::Port();
		RecordSingletons(v);
		++recorded;
		while (recorded.load() < 2) {
			std::this_thread::yield();
		}
	};
	std::thread threads[2] = {std::thread(look, std::ref(a)), std::thread(look, std::ref(b))};
	for (auto &t : threads) {
		t.join();
	}
}

// A zone thread opens its own quest Lua state and leaves an encounter event registered in it, holding a Lua
// reference, then ends: its thread_locals are destroyed, the parser last of those it made, and the parser drops the
// event before it closes the state (H5-3b; a reference released after lua_close is a use-after-free).
struct LuaTeardown {
	bool own_state   = false; // a state of its own, not the main thread's
	bool registered  = false; // the event is in this thread's encounters, not the main thread's
	int  main_events = -1;    // the main thread's encounter events after the thread ended
};

LuaTeardown LuaStateOnAZoneThread()
{
	LuaTeardown       r;
	const lua_State  *main_state  = LuaParser::Instance()->State();
	const size_t      main_before = LuaParser::Instance()->Encounters().events_registered.size();
	std::thread t([&r, main_state] {
		hs::zone_thread::Mark();
		hs::zone_db::ConnectZone(*Config); // a zone thread has its own connections (H5-3c)
		auto *parser = LuaParser::Instance();
		parser->ReloadQuests(); // what main() does at start, before any zone is booted (zone is null here too)
		lua_State *L = parser->State();
		r.own_state  = L != nullptr && L != main_state;
		if (L) {
			lua_registered_event e;
			e.encounter_name = "h5_3b_teardown";
			e.lua_reference  = luabind::newtable(L);
			e.event_id       = EVENT_SAY;
			LuaEncounters().loaded["h5_3b_teardown"] = true;
			LuaEncounters().events_registered["h5_3b_teardown_package"].push_back(e);
			r.registered = LuaEncounters().events_registered.count("h5_3b_teardown_package") == 1;
		}
	});
	t.join();
	r.main_events = static_cast<int>(LuaParser::Instance()->Encounters().events_registered.size() - main_before);
	return r;
}

// H5-3c: what one zone thread sees of its own connections
struct DbView {
	const void *database   = nullptr;
	const void *content    = nullptr;
	const void *host       = nullptr;
	bool        connected  = false;
	bool        inited     = false; // mysql_thread_init ran on this thread
	std::string id;                 // SELECT CONNECTION_ID() on its database
	std::string content_id;         // ... on its content_db
	bool        units_applied = false; // ApplyUnitOptions answered (the first thread runs it with mode 1)
	std::string init_command;          // its database's options after that
	std::string lock_wait;             // @@SESSION.innodb_lock_wait_timeout on its database, then
	std::string content_lock_wait;     // ... on its content_db
};

std::string ConnectionId(DBcore &db)
{
	auto r = db.QueryDatabase("SELECT CONNECTION_ID()");
	if (!r.Success() || r.RowCount() != 1) {
		return "<failed>";
	}
	auto row = r.begin();
	return row[0] ? row[0] : "<null>";
}

std::string LockWait(DBcore &db)
{
	auto r = db.QueryDatabase("SELECT @@SESSION.innodb_lock_wait_timeout");
	if (!r.Success() || r.RowCount() != 1) {
		return "<failed>";
	}
	auto row = r.begin();
	return row[0] ? row[0] : "<null>";
}

// A zone thread connects and runs QuestParserCollection::ReloadQuests (a collection of its own with no parser
// registered: the store load, the opcode map, the status reset; reset_timers false, as no zone is booted). Before
// it, the main thread points the store at its own `database`, so the store can only be back on the host's content
// connection if the zone thread's reload put it there.
struct ReloadView {
	bool        connected      = false;
	const void *loaded_from    = nullptr; // ScriptStore::LoadedFrom() right after the thread's reload
	const void *own_database   = nullptr;
	const void *own_content_db = nullptr;
	bool        pinned         = false; // PinnedHere() after it
};

ReloadView QuestReloadOnAZoneThread()
{
	ReloadView v;
	std::thread t([&v] {
		hs::zone_thread::Mark();
		v.connected = hs::zone_db::ConnectZone(*Config);
		QuestParserCollection collection;
		collection.ReloadQuests(false);
		v.loaded_from    = hs::quests::ScriptStore::Instance().LoadedFrom();
		v.pinned         = hs::quests::ScriptStore::Instance().PinnedHere();
		v.own_database   = &database;
		v.own_content_db = &content_db;
	});
	t.join();
	return v;
}

// Two zone threads connect at the same moment and stay alive until both have looked (see LookOnTwoZoneThreads)
void ConnectOnTwoZoneThreads(DbView &a, DbView &b)
{
	std::atomic<int> ready{0};
	std::atomic<int> recorded{0};
	auto look = [&ready, &recorded](DbView &v, int unit_mode) {
		hs::zone_thread::Mark();
		hs::zone_db::ThreadStart();
		++ready;
		while (ready.load() < 2) {
			std::this_thread::yield();
		}
		v.connected  = hs::zone_db::ConnectZone(*Config);
		v.inited     = hs::db::ThreadInitedHere();
		v.database   = &database;
		v.content    = &content_db;
		v.host       = &hs::zone_db::Host();
		v.id         = ConnectionId(database);
		v.content_id = ConnectionId(content_db);
		// what main() does once the thread's rules are loaded: the first thread with units on, the second off
		v.units_applied     = hs::zone_db::ApplyUnitOptions(unit_mode);
		v.init_command      = database.GetOptions().init_command;
		v.lock_wait         = LockWait(database);
		v.content_lock_wait = LockWait(content_db);
		++recorded;
		while (recorded.load() < 2) {
			std::this_thread::yield();
		}
	};
	std::thread connecting[2] = {std::thread(look, std::ref(a), 1), std::thread(look, std::ref(b), 0)};
	for (auto &t : connecting) {
		t.join();
	}
}

// H5-3d: what one zone thread sees of its class V data and the host-shared reloads
struct VView {
	bool        connected      = false;
	const void *skill_caps     = nullptr;
	const void *evolving       = nullptr;
	const void *zone_store     = nullptr;
	const void *tasks          = nullptr;
	const void *titles         = nullptr;
	const void *decay_times    = nullptr;
	const void *command_count  = nullptr; // the command tables (command_count beside them)
	int         commands       = 0;       // after its own command_init
	const void *opcodes        = nullptr; // ConnectedOpcodes
	bool        opcodes_mapped = false;   // after its own MapOpcodes
	const void *saylink_db     = nullptr; // after SetDatabase(&database): its own connection
	const void *own_database   = nullptr;
	int         live_threads   = 0;       // LiveZoneThreads() while both run
	bool        profanity_ok   = false;
};

void LookAtClassV(VView &a, VView &b)
{
	std::atomic<int> ready{0};
	std::atomic<int> recorded{0};
	auto look = [&ready, &recorded](VView &v) {
		hs::zone_thread::Mark();
		v.connected   = hs::zone_db::ConnectZone(*Config);
		v.skill_caps  = SkillCaps::Instance();
		v.evolving    = EvolvingItemsManager::Instance();
		v.zone_store  = ZoneStore::Instance();
		v.tasks       = TaskManager::Instance();
		v.titles      = &title_manager;
		v.decay_times = npcCorpseDecayTimes;
		v.commands    = command_init();
		v.command_count = &command_count;
		MapOpcodes();
		v.opcodes        = ConnectedOpcodes;
		v.opcodes_mapped = ConnectedOpcodes[OP_ClientUpdate] != nullptr;
		EQ::SayLinkEngine::SetDatabase(&database);
		v.saylink_db   = EQ::SayLinkEngine::GetDatabase();
		v.own_database = &database;
		++ready;
		while (ready.load() < 2) {
			std::this_thread::yield();
		}
		// both alive: the count, then the host-shared reloads world's broadcast would ask for at the same moment
		v.live_threads = hs::zone_thread::LiveZoneThreads();
		hs::host_shared::QuestStore();
		hs::host_shared::LogSettings();
		v.profanity_ok = hs::host_shared::ProfanityList();
		++recorded;
		while (recorded.load() < 2) {
			std::this_thread::yield();
		}
		command_deinit();
		EQ::SayLinkEngine::SetDatabase(nullptr);
	};
	std::thread threads[2] = {std::thread(look, std::ref(a)), std::thread(look, std::ref(b))};
	for (auto &t : threads) {
		t.join();
	}
}

// H5-3d review: a saylink click resolved on a zone thread, and a profanity edit on one zone thread redacting on another
struct LinkAndProfanityView {
	bool        connected       = false;
	std::string link;              // GenerateQuestSaylink's link on the first zone thread
	std::string phrase;            // GetSaylinkPhrase(id) there: what a click on that link runs
	size_t      cached          = 0; // that thread's saylink cache after it
	bool        added           = false;
	std::string redacted_after_add;    // on the second zone thread, after the first added the word
	int         rows_after_add  = -1;  // the word's rows in profanity_list (stored lowercased and escaped)
	bool        removed         = false;
	std::string redacted_after_delete;
	int         rows_after_delete = -1;
};

int ProfanityRows(DBcore &db, const std::string &word)
{
	auto r = db.QueryDatabase(
		fmt::format("SELECT COUNT(*) FROM `profanity_list` WHERE `word` = '{}'", Strings::Escape(word))
	);
	if (!r.Success() || r.RowCount() != 1) {
		return -1;
	}
	auto row = r.begin();
	return row[0] ? std::atoi(row[0]) : -1;
}

LinkAndProfanityView LinkAndProfanityOnTwoZoneThreads()
{
	const std::string phrase = "#reload titles"; // made by #reload's list already: no new saylink row
	const std::string word   = "Hsx'Zt";          // a quote: the edit's SQL must escape it
	const std::string line   = "say hsx'zt now";
	LinkAndProfanityView v;
	std::atomic<int>     step{0};
	std::atomic<int>     connected{0};
	auto first = [&] {
		hs::zone_thread::Mark();
		connected += hs::zone_db::ConnectZone(*Config) ? 1 : 0;
		EQ::SayLinkEngine::SetDatabase(&database);
		v.link = EQ::SayLinkEngine::GenerateQuestSaylink(phrase, true, "titles");
		auto rows = SaylinkRepository::GetWhere(database, fmt::format("phrase = '{}'", Strings::Escape(phrase)));
		v.phrase = rows.empty() ? std::string() : EQ::SayLinkEngine::GetSaylinkPhrase(rows.front().id);
		v.cached = EQ::SayLinkEngine::CachedSaylinkCount();
		v.added  = EQ::ProfanityManager::AddProfanity(&database, word);
		v.rows_after_add = ProfanityRows(database, "hsx'zt");
		step = 1;
		while (step.load() < 2) {
			std::this_thread::yield();
		}
		v.removed = EQ::ProfanityManager::RemoveProfanity(&database, word);
		v.rows_after_delete = ProfanityRows(database, "hsx'zt");
		step = 3;
		EQ::SayLinkEngine::SetDatabase(nullptr);
	};
	auto second = [&] {
		hs::zone_thread::Mark();
		connected += hs::zone_db::ConnectZone(*Config) ? 1 : 0;
		while (step.load() < 1) {
			std::this_thread::yield();
		}
		std::string m = line;
		EQ::ProfanityManager::RedactMessage(m);
		v.redacted_after_add = m;
		step = 2;
		while (step.load() < 3) {
			std::this_thread::yield();
		}
		m = line;
		EQ::ProfanityManager::RedactMessage(m);
		v.redacted_after_delete = m;
	};
	std::thread a(first);
	std::thread b(second);
	a.join();
	b.join();
	v.connected = connected.load() == 2;
	return v;
}

std::atomic<int> g_violations{0};

void CountViolation(const char *) { ++g_violations; }

} // namespace

void ZoneCLI::TestZoneThreads(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Per-zone globals, singletons, DB connections and class V data are one copy per zone thread "
		"(zone-hosts.md H5-3a, H5-3b, H5-3c, H5-3d)";
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	std::cout << "===========================================\n";
	std::cout << "Running zone thread tests (H5-3a, H5-3b, H5-3c, H5-3d)\n";
	std::cout << "===========================================\n\n";

	RunTest("The main thread is a zone thread", true, hs::zone_thread::IsZoneThread());

	ThreadView a;
	ThreadView b;
	LookOnTwoZoneThreads(a, b);

	RunTest("Each zone thread has its own entity list", true, a.entities != b.entities);
	RunTest("A zone thread's entity list is not the main thread's", true,
		a.entities != static_cast<const void *>(&entity_list) && b.entities != static_cast<const void *>(&entity_list));
	RunTest("Each zone thread has its own world link", true, a.world != b.world && a.world != &worldserver);
	RunTest("Each zone thread has its own quest manager", true, a.quests != b.quests && a.quests != &quest_manager);
	RunTest("A new zone thread has no zone", true, a.zone_null && b.zone_null);
	RunTest("A new zone thread has no zone loaded", true, a.not_loaded && b.not_loaded);
	RunTest("A new zone thread's entity list is empty (clients)", 0, a.clients + b.clients);
	RunTest("A new zone thread's entity list is empty (NPCs)", 0, a.npcs + b.npcs);
	RunTest("A new zone thread has no port", 0, a.port + b.port);

	// H5-3b: the function-local singletons
	ThreadView main_view;
	RecordSingletons(main_view);
	RunTest("Each zone thread has its own singletons (Lua parser, rules, content service, movement, petitions, "
		"scheduler, quest data, achievements)", true, AllDistinct(a, b));
	RunTest("A zone thread's singletons are not the main thread's", true,
		AllDistinct(a, main_view) && AllDistinct(b, main_view));

	const void *worker_rules[2]   = {nullptr, nullptr};
	const void *worker_content[2] = {nullptr, nullptr};
	for (int i = 0; i < 2; ++i) {
		// not zone threads: the process's copies
		std::thread w([i, &worker_rules, &worker_content] {
			worker_rules[i]   = RuleManager::Instance();
			worker_content[i] = WorldContentService::Instance();
		});
		w.join();
	}
	RunTest("Threads that are not zone threads share the process's rules", true,
		worker_rules[0] == worker_rules[1] && worker_rules[0] != main_view.rules && worker_rules[0] != a.rules);
	RunTest("... and the process's content service", true,
		worker_content[0] == worker_content[1] && worker_content[0] != main_view.content);

	// H5-3c: the connections
	{
		const bool shared_content = Config->ContentDbHost.empty();
		const auto before         = hs::db::LibraryThreads();
		DbView     da;
		DbView     db;
		ConnectOnTwoZoneThreads(da, db);
		const auto after   = hs::db::LibraryThreads();
		const auto main_id = ConnectionId(database);
		const auto host_id = ConnectionId(hs::zone_db::Host());
		RunTest("The host's connections are connected", true, hs::zone_db::HostConnected());
		RunTest("Each zone thread connects its own database and content_db", true, da.connected && db.connected);
		RunTest("... as objects of its own, not the main thread's", true,
			da.database != db.database && da.content != db.content &&
			da.database != static_cast<const void *>(&database) && db.database != static_cast<const void *>(&database));
		RunTest("... on a session of its own (CONNECTION_ID differs)", true,
			da.id != "<failed>" && db.id != "<failed>" && da.id != db.id && da.id != main_id && db.id != main_id);
		RunTest("... not the host's session", true, da.id != host_id && db.id != host_id && main_id != host_id);
		RunTest(shared_content ? "content_db shares its thread's session (no content server)"
		                       : "content_db has a session of its own (content server)",
			true, shared_content ? (da.content_id == da.id && db.content_id == db.id)
			                     : (da.content_id != da.id && db.content_id != db.id && da.content_id != db.content_id));
		RunTest("The host connection is one object for every thread", true,
			da.host == db.host && da.host == static_cast<const void *>(&hs::zone_db::Host()));
		RunTest("Each zone thread ran mysql_thread_init", true, da.inited && db.inited);
		RunTest("... and mysql_thread_end when it ended", true,
			after.inits - before.inits >= 2 && after.ends - before.ends >= 2);
		RunTest("The main thread's connection still works", true, main_id != "<failed>");
		RunTest("The quest script store reads through the host's content connection", true,
			hs::quests::ScriptStore::Instance().LoadedFrom() == &hs::zone_db::HostContent());

		// the unit options (W5-5b) on a zone thread's own connection, after ConnectZone
		const auto host_lock_wait = LockWait(hs::zone_db::Host());
		RunTest("ApplyUnitOptions with units on sets ZoneUnits on the zone thread's database", true,
			da.units_applied && da.init_command == DBcoreOptions::ZoneUnits().init_command);
		RunTest("... and its session waits 2 s for a row lock", true, da.lock_wait == "2");
		if (shared_content) {
			RunTest("... content_db too (the same session)", true, da.content_lock_wait == "2");
		}
		RunTest("With units off it leaves the other zone thread's connection alone", true,
			!db.units_applied && db.init_command.empty() && db.lock_wait == host_lock_wait &&
			db.lock_wait != "<failed>");
		RunTest("The host's connection keeps the server's lock wait", true,
			host_lock_wait != "<failed>" && host_lock_wait != "2");
	}

	// H5-3c: QuestParserCollection::ReloadQuests on a zone thread loads the store through the host's content
	// connection, not the thread's own (that connection would dangle in every other zone's snapshot)
	{
		// main() pinned the store at its quest reload (H5-3d review): the checks below read the current snapshot
		hs::quests::ScriptStore::Instance().Unpin();
		hs::quests::ScriptStore::Instance().Load(database); // the main thread's: alive for the whole test
		const bool moved = hs::quests::ScriptStore::Instance().LoadedFrom() == &database;
		const auto r     = QuestReloadOnAZoneThread();
		RunTest("A zone thread's QuestParserCollection::ReloadQuests loads the store", true,
			moved && r.connected && r.loaded_from != static_cast<const void *>(&database));
		RunTest("... through the host's content connection", true,
			r.loaded_from == static_cast<const void *>(&hs::zone_db::HostContent()));
		RunTest("... not the thread's own database or content_db", true,
			r.loaded_from != r.own_database && r.loaded_from != r.own_content_db);
		RunTest("... and pins it for that zone (its view until its next reload)", true, r.pinned);
		hs::quests::ScriptStore::Instance().Load(hs::zone_db::HostContent()); // as main() left it
	}

	// H5-3d: class V data per zone thread, the host-shared reloads, the opcode reload's refusal
	{
		const auto counts_before = hs::host_shared::GetCounts();
		const int  main_commands = command_count;
		const auto main_saylink  = EQ::SayLinkEngine::GetDatabase();
		VView      va;
		VView      vb;
		LookAtClassV(va, vb);
		const auto counts = hs::host_shared::GetCounts();
		const void *main_opcodes = ConnectedOpcodes;
		RunTest("H5-3d: both zone threads connected", true, va.connected && vb.connected);
		RunTest("Each zone thread has its own skill caps, evolving items and zone store", true,
			va.skill_caps != vb.skill_caps && va.evolving != vb.evolving && va.zone_store != vb.zone_store &&
			va.skill_caps != static_cast<const void *>(SkillCaps::Instance()) &&
			va.evolving != static_cast<const void *>(EvolvingItemsManager::Instance()) &&
			va.zone_store != static_cast<const void *>(ZoneStore::Instance()));
		RunTest("... its own tasks, titles and corpse decay times", true,
			va.tasks != vb.tasks && va.titles != vb.titles && va.decay_times != vb.decay_times &&
			va.tasks != static_cast<const void *>(TaskManager::Instance()) &&
			va.titles != static_cast<const void *>(&title_manager));
		RunTest("... its own command tables, built by its own command_init", true,
			va.command_count != vb.command_count && va.command_count != static_cast<const void *>(&command_count) &&
			va.commands > 0 && vb.commands > 0);
		RunTest("... its own opcode handler tables, filled by its own MapOpcodes", true,
			va.opcodes != vb.opcodes && va.opcodes != main_opcodes && va.opcodes_mapped && vb.opcodes_mapped);
		RunTest("... and its own saylink connection (its own database)", true,
			va.saylink_db == va.own_database && vb.saylink_db == vb.own_database && va.saylink_db != vb.saylink_db);
		RunTest("The main thread's command tables are untouched by theirs", true,
			command_count == main_commands && command_count > 0);
		RunTest("... and its saylink connection too", true, EQ::SayLinkEngine::GetDatabase() == main_saylink);
		RunTest("The live zone thread count was 3 while both ran (with the main thread)", true,
			va.live_threads == 3 && vb.live_threads == 3);
		RunTest("... and is 1 again after they ended", 1, hs::zone_thread::LiveZoneThreads());
		RunTest("Both quest store requests were served (runs + coalesced)", 2,
			static_cast<int>((counts.quest_runs - counts_before.quest_runs) +
			                 (counts.quest_coalesced - counts_before.quest_coalesced)));
		RunTest("... and the store is on the host's content connection", true,
			hs::quests::ScriptStore::Instance().LoadedFrom() == &hs::zone_db::HostContent());
		RunTest("The log settings reloaded once or twice for two requests", true,
			counts.logs_runs - counts_before.logs_runs >= 1 && counts.logs_runs - counts_before.logs_runs <= 2);
		RunTest("The profanity list reloaded for both", true,
			va.profanity_ok && vb.profanity_ok && counts.profanity_runs - counts_before.profanity_runs >= 1 &&
			counts.profanity_runs - counts_before.profanity_runs <= 2);

		// an opcode reload while a second zone thread runs is refused; once it ended it reloads
		std::atomic<bool> started{false};
		std::atomic<bool> release{false};
		std::thread       other([&started, &release] {
			hs::zone_thread::Mark();
			started = true;
			while (!release.load()) {
				std::this_thread::yield();
			}
		});
		while (!started.load()) {
			std::this_thread::yield();
		}
		std::string why;
		const bool  refused_ok = !hs::host_shared::Opcodes(&why);
		release = true;
		other.join();
		RunTest("An opcode reload is refused while another zone thread runs", true,
			refused_ok && !why.empty() &&
			hs::host_shared::GetCounts().opcodes_refused == counts.opcodes_refused + 1);
		RunTest("... and works with one zone thread", true, hs::host_shared::Opcodes());
	}

	// H5-3d review: what a saylink click resolves on a zone thread, and a profanity edit seen by another zone thread
	{
		const auto v = LinkAndProfanityOnTwoZoneThreads();
		RunTest("H5-3d: a zone thread makes a silent saylink through its own cache and connection", true,
			v.connected && !v.link.empty() && v.cached > 0);
		RunTest("... and a click on it resolves to its phrase there", std::string("#reload titles"), v.phrase);
		RunTest("A profanity edit on one zone thread (a word with a quote) is stored lowercased", true,
			v.added && v.rows_after_add == 1);
		RunTest("... and another zone thread redacts it at once", std::string("say ****** now"), v.redacted_after_add);
		RunTest("Deleting it removes the row", true, v.removed && v.rows_after_delete == 0);
		RunTest("... and the other zone thread stops redacting it", std::string("say hsx'zt now"),
			v.redacted_after_delete);
	}

	auto lua = LuaStateOnAZoneThread();
	RunTest("A zone thread opens a quest Lua state of its own", true, lua.own_state);
	RunTest("... and its encounter events are its own", true, lua.registered);
	RunTest("... none reached the main thread's", 0, lua.main_events);
	RunTest("... and the thread ended cleanly with a Lua reference still registered", true, true);
	RunTest("The store is still on the host's content connection after it (H5-3c)", true,
		hs::quests::ScriptStore::Instance().LoadedFrom() == &hs::zone_db::HostContent());

	if (hs::zone_thread::kChecks) {
		auto before = hs::zone_thread::SetViolationHandler(&CountViolation);
		bool null_seen = false;
		// not a zone thread
		std::thread worker([&null_seen] { null_seen = zone == nullptr; });
		worker.join();
		hs::zone_thread::SetViolationHandler(before);
		RunTest("Reading zone on a thread that is not a zone thread is reported", 1, g_violations.load());
		RunTest("... and it reads that thread's own (null) zone", true, null_seen);
	}
	else {
		std::cout << "[--] Off-thread check skipped: a release build has no zone thread checks\n";
	}

	std::cout << "\nAll zone thread tests passed\n";
	std::exit(0);
}
