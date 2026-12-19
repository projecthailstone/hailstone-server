#pragma once

// Zone-level state (common/zone_state/zone_records.h, docs/server/zone-state.md 3.1, 3.5, 3.6; slice S5-2): a
// scripted zone saved, loaded into a fresh zone and saved again gives the same bytes; timers survive a clock offset;
// the free-id queue keeps its order; defaults are left out; malformed records are refused; size and diff tools.
//
// The zone itself cannot be built in a unit test (it is process-global until the zone-host slices), so the scripted
// zone below holds the same kinds of live objects the zone does (Timers, a free-id queue, uids, doors, ground spawns,
// traps, spawn points and areas) and reads and writes them the way zone/zone_state.cpp does.

#include "common/timer.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <map>
#include <queue>
#include <string>
#include <vector>

extern thread_local uint32 current_time; // common/timer.cpp (thread_local since H5-2): the process clock every Timer counts against

class ZoneStateZoneTest : public Test::Suite {
public:
	ZoneStateZoneTest()
	{
		TEST_ADD(ZoneStateZoneTest::ScriptedZoneRoundTripTest);
		TEST_ADD(ZoneStateZoneTest::RecordsRoundTripTest);
		TEST_ADD(ZoneStateZoneTest::TimerRebaseTest);
		TEST_ADD(ZoneStateZoneTest::IdQueueOrderTest);
		TEST_ADD(ZoneStateZoneTest::IdRekeyPlanTest);
		TEST_ADD(ZoneStateZoneTest::UidNeverBackTest);
		TEST_ADD(ZoneStateZoneTest::DefaultsLeftOutTest);
		TEST_ADD(ZoneStateZoneTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateZoneTest::UnknownKindSkippedTest);
		TEST_ADD(ZoneStateZoneTest::DigestAndSizeTest);
		TEST_ADD(ZoneStateZoneTest::DiffTest);
	}

private:
	using TimerState = hs::zone_state::TimerState;

	// -----------------------------------------------------------------------------------------------------------------
	// A scripted zone: live objects with process-clock timers, like zone/zone_state.cpp reads.

	struct LiveDoor {
		uint16 entity_id = 0;
		uint64 uid = 0;
		uint32 door_id = 0;
		bool   open = false;
		Timer  close_timer{5000};
		bool   triggered = false;
	};

	struct LiveSpawn {
		uint32 spawn2_id = 0;
		bool   enabled = true;
		Timer  timer{100000};
		uint32 respawn_s = 0;
		uint32 kill_count = 0;
		bool   npc_up = false;
	};

	struct ScriptedZone {
		std::map<std::string, std::string> variables;
		std::vector<std::pair<std::string, Timer>> timers;
		std::vector<int32>  signals;
		Timer               spawn2_timer{1000};
		Timer               mob_settle_timer;
		Timer              *instance_timer = nullptr;
		std::queue<uint16>  free_ids;
		uint32              uid_era = 0;
		uint32              uid_counter = 0;
		std::vector<LiveDoor>  doors;
		std::vector<LiveSpawn> spawns;
		std::vector<hs::zone_state::AreaRecord> areas;

		ScriptedZone()
		{
			for (uint16 i = 1; i <= 1500; ++i) {
				free_ids.push(i);
			}
		}
		~ScriptedZone() { delete instance_timer; }
		ScriptedZone(const ScriptedZone &) = delete;
		ScriptedZone &operator=(const ScriptedZone &) = delete;

		uint16 TakeId()
		{
			const uint16 id = free_ids.front();
			free_ids.pop();
			return id;
		}
		uint64 NextUid() { return (static_cast<uint64>(uid_era) << 32) | ++uid_counter; }

		void Gather(hs::zone_state::ZoneLevelState &s) const
		{
			namespace zs = hs::zone_state;
			s = zs::ZoneLevelState{};
			s.zone.variables = variables;
			for (const auto &[name, t] : timers) {
				s.zone.timers.push_back(zs::NamedTimer{name, t.SaveState()});
			}
			s.zone.signals          = signals;
			s.zone.spawn2_timer     = spawn2_timer.SaveState();
			s.zone.mob_settle_timer = mob_settle_timer.SaveState();
			if (instance_timer) {
				s.zone.instance_timer = instance_timer->SaveState();
			}
			std::queue<uint16> q = free_ids;
			while (!q.empty()) {
				s.ids.free_ids.push_back(q.front());
				q.pop();
			}
			s.ids.uid_era     = uid_era;
			s.ids.uid_counter = uid_counter;
			for (const auto &d : doors) {
				zs::DoorRecord r;
				r.entity_id   = d.entity_id;
				r.door_id     = d.door_id;
				r.db_id       = 9000 + d.door_id;
				r.open        = d.open;
				r.close_timer = d.close_timer.SaveState();
				r.triggered   = d.triggered;
				s.doors[d.uid] = r;
			}
			for (const auto &sp : spawns) {
				zs::SpawnRecord r;
				r.spawn2_id  = sp.spawn2_id;
				r.enabled    = sp.enabled;
				r.timer      = sp.timer.SaveState();
				r.respawn_s  = sp.respawn_s;
				r.kill_count = sp.kill_count;
				r.npc_up     = sp.npc_up;
				s.spawns[zs::SpawnUid(sp.spawn2_id)] = r;
			}
			for (const auto &a : areas) {
				s.areas[zs::AreaUid(a.id)] = a;
			}
		}

		// A fresh zone built from content, then the state put in: what a load does.
		void Apply(const hs::zone_state::ZoneLevelState &s)
		{
			variables = s.zone.variables;
			timers.clear();
			for (const auto &t : s.zone.timers) {
				timers.emplace_back(t.name, Timer(t.timer.period_ms));
				timers.back().second.LoadState(t.timer);
			}
			signals = s.zone.signals;
			spawn2_timer.LoadState(s.zone.spawn2_timer);
			mob_settle_timer.LoadState(s.zone.mob_settle_timer);
			delete instance_timer;
			instance_timer = nullptr;
			if (s.zone.instance_timer) {
				instance_timer = new Timer();
				instance_timer->LoadState(*s.zone.instance_timer);
			}
			std::queue<uint16> q;
			for (uint16 id : s.ids.free_ids) {
				q.push(id);
			}
			free_ids.swap(q);
			uid_era     = s.ids.uid_era;
			uid_counter = s.ids.uid_counter;
			doors.clear();
			for (const auto &[uid, r] : s.doors) {
				LiveDoor d;
				d.entity_id = r.entity_id;
				d.uid       = uid;
				d.door_id   = r.door_id;
				d.open      = r.open;
				d.close_timer.LoadState(r.close_timer);
				d.triggered = r.triggered;
				doors.push_back(d);
			}
			spawns.clear();
			for (const auto &[uid, r] : s.spawns) {
				LiveSpawn sp;
				sp.spawn2_id  = r.spawn2_id;
				sp.enabled    = r.enabled;
				sp.timer.LoadState(r.timer);
				sp.respawn_s  = r.respawn_s;
				sp.kill_count = r.kill_count;
				sp.npc_up     = r.npc_up;
				spawns.push_back(sp);
			}
			areas.clear();
			for (const auto &[uid, a] : s.areas) {
				areas.push_back(a);
			}
		}
	};

	static hs::zone_state::Header MakeHeader()
	{
		hs::zone_state::Header h;
		h.zone_id          = 202;
		h.instance_id      = 0;
		h.instance_version = 0;
		h.seq              = 4242;
		h.content_set_id   = 3;
		h.content_version  = 17;
		h.wall_ms          = 1765584000000ull;
		return h;
	}

	static std::string Save(const hs::zone_state::ZoneLevelState &s, bool compress = false)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddZoneLevel(b, s);
		std::string error;
		std::string blob = b.Finish(MakeHeader(), error, compress);
		if (blob.empty()) {
			throw std::runtime_error("save failed: " + error);
		}
		return blob;
	}

	static bool Load(const std::string &bytes, hs::zone_state::ZoneLevelState &s, std::string &error)
	{
		hs::zone_state::Blob blob;
		std::vector<std::string> skipped;
		std::vector<std::string> dropped;
		return hs::zone_state::ParseBlob(bytes, blob, error) && hs::zone_state::CheckSections(blob, dropped, error) &&
			hs::zone_state::ReadZoneLevel(blob, s, skipped, error);
	}

	// The scripted zone: what zs_zone.quest does live (a door opened, zone timers and variables, a ground spawn
	// picked), plus queued signals, an instance timer, spawn points with a dead NPC and a churned id queue.
	static void Script(ScriptedZone &z)
	{
		current_time = 500000;
		z.uid_era = 1765584;
		for (uint32 i = 0; i < 12; ++i) {
			LiveDoor d;
			d.entity_id = z.TakeId();
			d.uid       = z.NextUid();
			d.door_id   = i + 1;
			z.doors.push_back(d);
		}
		for (uint32 i = 0; i < 20; ++i) {
			LiveSpawn sp;
			sp.spawn2_id = 3000 + i * 7;
			sp.respawn_s = 640;
			sp.npc_up    = true;
			sp.timer.Disable();
			z.spawns.push_back(sp);
		}
		// Entities come and go: ids go back to the free queue in the order they are freed.
		std::vector<uint16> held;
		for (int i = 0; i < 30; ++i) {
			held.push_back(z.TakeId());
			z.NextUid();
		}
		for (int i : {17, 3, 29, 0, 11}) {
			z.free_ids.push(held[i]);
		}

		current_time += 1234;
		z.doors[4].open = true;
		z.doors[4].close_timer.Start();
		z.doors[4].triggered = true;
		z.variables["event_phase"] = "2";
		z.variables["zs_zone"]     = "opened door 5";
		z.timers.emplace_back("zs_short", Timer(5000));
		z.timers.back().second.Start(5000, false);
		z.timers.emplace_back("zs_long", Timer(600000));
		z.timers.back().second.Start(600000, false);
		z.signals = {7, -2, 99};
		z.spawns[3].npc_up     = false;
		z.spawns[3].kill_count = 1;
		z.spawns[3].timer.Start(640000);
		z.spawns[9].enabled    = false;
		z.instance_timer = new Timer(3600000);
		z.areas.push_back(hs::zone_state::AreaRecord{5, 1, -10.0f, 10.0f, -20.0f, 20.0f, -5.0f, 5.0f});
		z.areas.push_back(hs::zone_state::AreaRecord{-3, 2, 0.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f});
		current_time += 777;
		z.mob_settle_timer.Start(30000);
	}

	// Save the scripted zone, load it into a fresh zone at a later clock, save again: same bytes (zone-state.md 6.3).
	void ScriptedZoneRoundTripTest()
	{
		ScriptedZone z;
		Script(z);
		hs::zone_state::ZoneLevelState saved;
		z.Gather(saved);
		const std::string first = Save(saved);

		// Another process: another clock.
		current_time = 90000000;
		hs::zone_state::ZoneLevelState read;
		std::string error;
		TEST_ASSERT_MSG(Load(first, read, error), error.c_str());
		ScriptedZone fresh;
		fresh.Apply(read);
		hs::zone_state::ZoneLevelState again;
		fresh.Gather(again);
		const std::string second = Save(again);
		TEST_ASSERT(first == second);
		TEST_ASSERT(saved == again);

		// Compressed too.
		hs::zone_state::ZoneLevelState read_c;
		TEST_ASSERT(Load(Save(saved, true), read_c, error));
		TEST_ASSERT(read_c == saved);
	}

	// Every field of every record kind survives encode and decode.
	void RecordsRoundTripTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState s;
		s.zone.variables = {{"a", "1"}, {"b", std::string("x\0y", 3)}};
		s.zone.timers = {{"t1", Timer::DefaultState(100)}, {"t0", zs::DisabledTimer(7)}};
		s.zone.paused_timers = {{"p", 1234}, {"q", 0}};
		s.zone.signals = {1, -1, 2147483647, -2147483647 - 1};
		s.zone.eq_hour = 13;
		s.zone.eq_minute = 59;
		s.zone.eq_day = 28;
		s.zone.eq_month = 12;
		s.zone.eq_year = 3100;
		s.zone.eq_start_real = 1765584000;
		s.zone.eq_timezone = -60;
		s.zone.weather = 1;
		s.zone.weather_intensity = 7;
		s.zone.weather_next = 1765584123;
		s.zone.weather_timer = Timer::DefaultState(60000);
		s.zone.instance_shutdown_timer = TimerState{true, -5, 20000, 20000, false};
		s.zone.autoshutdown_timer = TimerState{true, 1000, 5000, 5000, false};
		s.zone.clientauth_timer = zs::DisabledTimer(60000);
		s.zone.initgrids_timer = TimerState{true, 9000, 10000, 10000, true};
		s.zone.qglobal_purge_timer = TimerState{true, 1, 30000, 30000, false};
		s.zone.spawn2_timer = TimerState{true, 0, 1000, 1000, false};
		s.zone.hot_reload_timer = TimerState{true, 999, 1000, 1000, false};
		s.zone.fellowship_timer = TimerState{true, 12, 30000, 15000, false};
		s.zone.fellowship_buff_timer = TimerState{true, 5000, 6000, 6000, false};
		s.zone.mob_settle_timer = TimerState{true, 3000, 30000, 0, false};
		s.zone.settle_old_client_count = 4;
		zs::ClientAuth a;
		a.ip = 0x0100007f;
		a.wid = 3;
		a.account_id = 77;
		a.admin = -1;
		a.character_id = 991;
		a.ls_id = 5;
		a.tells_off = true;
		a.character_name = "Testone";
		a.ls_key = "abcdefghij";
		a.stale = true;
		a.hailstone_protocol = 1;
		a.hailstone_caps = 0xF;
		a.hailstone_content = 12;
		a.hailstone_zoning = true;
		a.hailstone_session = 0xFEDCBA9876543210ull;
		a.hailstone_local = true;
		s.zone.client_auth = {a, zs::ClientAuth{}};
		s.zone.spawn_conditions = {{1, 0}, {2, -3}, {9, 12}};
		s.zone.spawn_condition_minute_timer = TimerState{true, 100, 3000, 3000, false};
		s.zone.discovered_items = {1001, 20, 1001};
		s.zone.hotzone = true;
		s.ids.free_ids = {5, 1, 1500, 2000};
		s.ids.uid_era = 0x7FFFFFFF;
		s.ids.uid_counter = 0xFFFFFFFF;
		s.ids.trap_timer = zs::DisabledTimer(1000);

		zs::SpawnRecord sp;
		sp.spawn2_id = 0xFFFFFFFF;
		sp.enabled = false;
		sp.timer = zs::DisabledTimer(100000);
		sp.respawn_s = 1;
		sp.variance = 2;
		sp.kill_count = 3;
		sp.current_npc_id = 4;
		sp.npc_up = true;
		sp.despawned = true;
		s.spawns[zs::SpawnUid(sp.spawn2_id)] = sp;

		zs::DoorRecord d;
		d.entity_id = 65535;
		d.door_id = 200;
		d.db_id = 123456;
		d.open = true;
		d.close_timer = TimerState{true, 4000, 5000, 5000, false};
		d.triggered = true;
		d.disable_timer = true;
		s.doors[(1ull << 32) | 1] = d;

		zs::GroundSpawnRecord g;
		g.entity_id = 77;
		g.item_id = 13073;
		g.name = "IT63_ACTORDEF";
		g.x = 1.5f;
		g.y = -2.25f;
		g.z = 0.0f;
		g.heading = 511.0f;
		g.respawn_timer = TimerState{true, 59000, 60000, 60000, false};
		g.decay_timer = Timer::DefaultState(300000);
		s.ground_spawns[(1ull << 32) | 2] = g;

		zs::TrapRecord t;
		t.entity_id = 9;
		t.trap_id = 42;
		t.db_id = 43;
		t.x = 1.0f;
		t.y = 2.0f;
		t.z = 3.0f;
		t.respawn_timer = TimerState{true, 100, 600000, 600000, false};
		t.check_area_timer = zs::DisabledTimer(1000);
		t.reset_timer = TimerState{true, 1, 5000, 5000, false};
		t.detected = true;
		t.disarmed = true;
		t.times_triggered = 2;
		t.character_id = 991;
		t.max_z_diff = 10.0f;
		t.radius = 15.0f;
		t.chance = 50;
		t.effect = 4;
		t.effect_value = -100;
		t.effect_value2 = 100;
		t.skill = 35;
		t.level = 50;
		t.respawn_time = 600;
		t.respawn_var = 60;
		t.triggered_number = 3;
		t.group = 1;
		t.despawn_when_triggered = true;
		t.undetectable = true;
		t.message = "A trap springs!";
		s.traps[(1ull << 32) | 3] = t;

		s.areas[zs::AreaUid(-7)] = zs::AreaRecord{-7, 3, 1, 2, 3, 4, 5, 6};

		zs::ZoneLevelState read;
		std::string error;
		const std::string bytes = Save(s);
		TEST_ASSERT_MSG(Load(bytes, read, error), error.c_str());
		TEST_ASSERT(read.zone == s.zone);
		TEST_ASSERT(read.ids == s.ids);
		TEST_ASSERT(read.spawns == s.spawns);
		TEST_ASSERT(read.doors == s.doors);
		TEST_ASSERT(read.ground_spawns == s.ground_spawns);
		TEST_ASSERT(read.traps == s.traps);
		TEST_ASSERT(read.areas == s.areas);
		TEST_ASSERT(Save(read) == bytes);
	}

	// A timer saved in one process and loaded in another, whose clock is elsewhere (and wraps), fires on time.
	void TimerRebaseTest()
	{
		current_time = 1000;
		Timer t(5000);
		current_time = 3000;
		Timer accurate(1000, true);
		current_time = 3500; // t: 2500 ms left; accurate: 500 ms left
		hs::zone_state::ZoneLevelState s;
		s.zone.timers.push_back({"t", t.SaveState()});
		s.zone.timers.push_back({"a", accurate.SaveState()});
		const std::string bytes = Save(s);

		current_time = 0xFFFFFFFFu - 1000; // the new process's clock wraps during the timer
		hs::zone_state::ZoneLevelState read;
		std::string error;
		TEST_ASSERT_MSG(Load(bytes, read, error), error.c_str());
		Timer u;
		u.LoadState(read.zone.timers[0].timer);
		Timer v;
		v.LoadState(read.zone.timers[1].timer);
		TEST_ASSERT_EQUALS(u.GetRemainingTime(), 2500u);
		TEST_ASSERT_EQUALS(v.GetRemainingTime(), 500u);
		TEST_ASSERT(read.zone.timers[1].timer.accurate);
		current_time += 2499;
		TEST_ASSERT(!u.Check());
		current_time += 2;
		TEST_ASSERT(u.Check());
	}

	// The free-id queue keeps its order, not just its contents (zone-state.md 2.4).
	void IdQueueOrderTest()
	{
		ScriptedZone z;
		Script(z);
		hs::zone_state::ZoneLevelState saved;
		z.Gather(saved);
		std::string error;
		hs::zone_state::ZoneLevelState read;
		TEST_ASSERT(Load(Save(saved), read, error));
		ScriptedZone fresh;
		fresh.Apply(read);
		// Both zones hand out the same ids in the same order from here on.
		for (int i = 0; i < 1500 - 12 - 30 + 5; ++i) {
			TEST_ASSERT_EQUALS(z.TakeId(), fresh.TakeId());
		}
		TEST_ASSERT_EQUALS(z.NextUid(), fresh.NextUid());

		// A queue with an id twice, or id 0, is refused.
		hs::zone_state::ZoneLevelState bad;
		bad.ids.free_ids = {4, 5, 4};
		TEST_ASSERT(!Load(Save(bad), read, error));
		bad.ids.free_ids = {0};
		TEST_ASSERT(!Load(Save(bad), read, error));
	}

	// The id plan zone/zone_state.cpp's ZoneAccess::Apply runs (IdRekeyPlan): moves into free ids, chains where an id
	// given back by one entity is taken by the next, held ids, swaps (refused: each id is held by the other), and the
	// rebuilt queue's order (saved order, then the queue at the start, then the ids given back).
	void IdRekeyPlanTest()
	{
		namespace zs = hs::zone_state;
		bool held = false;
		{
			zs::IdRekeyPlan plan({3, 4, 5, 6});
			TEST_ASSERT(plan.Take(10, 5, held) && !held);  // 5 is free: A moves, 10 is given back
			TEST_ASSERT(plan.Take(11, 10, held) && !held); // B takes the 10 A gave back
			TEST_ASSERT(plan.Take(12, 11, held) && !held); // and C the 11 B gave back
			TEST_ASSERT(!plan.Take(20, 30, held) && held); // 30 is held here: D keeps 20
			TEST_ASSERT(!plan.Take(7, 7, held) && !held);  // already right
			TEST_ASSERT(!plan.Take(8, 0, held) && !held);  // no saved id
			TEST_ASSERT(!plan.Take(13, 5, held) && held);  // 5 was taken by A in this load
			TEST_ASSERT(!plan.IsFree(5) && !plan.IsFree(10) && !plan.IsFree(11) && plan.IsFree(12));

			size_t held_saved = 0;
			const std::vector<uint16> q = plan.BuildQueue({6, 30, 5, 99, 3}, held_saved);
			const std::vector<uint16> want{6, 3, 4, 12};
			TEST_ASSERT(q == want);
			TEST_ASSERT_EQUALS(held_saved, 3u); // 30, 5 and 99 are not free here
		}
		{
			// A swap: each wants the other's id; neither is free, so both keep theirs and the queue is unchanged.
			zs::IdRekeyPlan plan({9});
			TEST_ASSERT(!plan.Take(5, 6, held) && held);
			TEST_ASSERT(!plan.Take(6, 5, held) && held);
			size_t held_saved = 0;
			const std::vector<uint16> q = plan.BuildQueue({}, held_saved);
			TEST_ASSERT(q == std::vector<uint16>{9});
			TEST_ASSERT_EQUALS(held_saved, 0u);
		}
		{
			// Every id stays exactly once in the zone: the queue and the moved entities' ids never share one.
			zs::IdRekeyPlan plan({1, 2, 3});
			TEST_ASSERT(plan.Take(50, 2, held));
			TEST_ASSERT(plan.Take(51, 50, held));
			size_t held_saved = 0;
			const std::vector<uint16> q = plan.BuildQueue({3, 2, 1}, held_saved);
			TEST_ASSERT((q == std::vector<uint16>{3, 1, 51}));
			TEST_ASSERT_EQUALS(held_saved, 1u);
		}
	}

	// Rule 1, a uid is never reused: a load never winds the uid generator back.
	void UidNeverBackTest()
	{
		namespace zs = hs::zone_state;
		// Same process: saved at counter 100, three NPCs spawned since (101-103), then the save is loaded. The next
		// uid is 104, not 101 again.
		zs::UidCursor c = zs::UidCursorAfterLoad({7, 103}, {7, 100});
		TEST_ASSERT((c == zs::UidCursor{7, 103}));
		// Same era, the file ahead (a save loaded into a zone that has handed out fewer): the file's counter.
		c = zs::UidCursorAfterLoad({7, 40}, {7, 100});
		TEST_ASSERT((c == zs::UidCursor{7, 100}));
		// Another era (a restart): this boot's era and counter stay; the old era may have gone on in the old
		// process after the save.
		c = zs::UidCursorAfterLoad({9, 2}, {7, 100});
		TEST_ASSERT((c == zs::UidCursor{9, 2}));
		c = zs::UidCursorAfterLoad({7, 2}, {9, 100}); // a file of a later era is not taken either
		TEST_ASSERT((c == zs::UidCursor{7, 2}));
		// Loading a zone's own state at the same tick (verify) changes nothing.
		c = zs::UidCursorAfterLoad({7, 103}, {7, 103});
		TEST_ASSERT((c == zs::UidCursor{7, 103}));
	}

	// Rule 4: a field equal to its default is not written. A timer that is not its default is written whole, and a
	// constructor-enabled timer disabled at runtime is written (enabled = 0).
	void DefaultsLeftOutTest()
	{
		namespace zs = hs::zone_state;
		TEST_ASSERT(zs::EncodeIds(zs::IdsRecord{}).empty());
		TEST_ASSERT(zs::EncodeZone(zs::ZoneRecord{}).empty());
		zs::SpawnRecord sp;
		// respawn and variance are always written: two one-byte varints with their keys
		TEST_ASSERT_EQUALS(zs::EncodeSpawn(sp).bytes().size(), 4u);
		sp.timer.enabled = false; // Timer(100000) disabled at runtime
		TEST_ASSERT(zs::EncodeSpawn(sp).bytes().size() > 4u);
		zs::ZoneLevelState s;
		s.spawns[zs::SpawnUid(1)] = sp;
		zs::ZoneLevelState read;
		std::string error;
		TEST_ASSERT(Load(Save(s), read, error));
		TEST_ASSERT(!read.spawns[zs::SpawnUid(1)].timer.enabled);
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		std::string error;
		zs::ZoneLevelState read;

		// A field of the wrong wire type.
		{
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			zs::Fields f;
			f.Bytes(zs::kTagDoorEntityId, "x");
			b.Add(zs::kSectionDoors, 5, zs::kKindDoor, f);
			const std::string blob = b.Finish(MakeHeader(), error);
			TEST_ASSERT(!blob.empty());
			TEST_ASSERT(!Load(blob, read, error));
		}
		// A timer field that holds no timer record.
		{
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			zs::Fields f;
			zs::NestedList l;
			l.Add(zs::kKindZoneSignal, zs::Fields{});
			f.Varint(zs::kTagDoorEntityId, 1).Nested(zs::kTagDoorCloseTimer, l);
			b.Add(zs::kSectionDoors, 5, zs::kKindDoor, f);
			TEST_ASSERT(!Load(b.Finish(MakeHeader(), error), read, error));
		}
		// No zone record.
		{
			zs::StateBuilder b;
			b.Add(zs::kSectionIds, 0, zs::kKindIds, zs::Fields{});
			TEST_ASSERT(!Load(b.Finish(MakeHeader(), error), read, error));
		}
		// A record added twice.
		{
			zs::StateBuilder b;
			b.Add(zs::kSectionIds, 0, zs::kKindIds, zs::Fields{});
			b.Add(zs::kSectionIds, 0, zs::kKindIds, zs::Fields{});
			TEST_ASSERT(b.Finish(MakeHeader(), error).empty());
		}
		// A spawn record whose uid is not a spawn point's.
		{
			zs::StateBuilder b;
			zs::AddZoneLevel(b, zs::ZoneLevelState{});
			b.Add(zs::kSectionSpawns, 12, zs::kKindSpawn, zs::EncodeSpawn(zs::SpawnRecord{}));
			TEST_ASSERT(!Load(b.Finish(MakeHeader(), error), read, error));
		}
	}

	// A record kind of a later slice in a section S5-2 reads is skipped and named (kind 9: 3 is slice WC's world
	// container since wave 7).
	void UnknownKindSkippedTest()
	{
		namespace zs = hs::zone_state;
		zs::StateBuilder b;
		zs::ZoneLevelState s;
		s.zone.variables["k"] = "v";
		zs::AddZoneLevel(b, s);
		zs::Fields f;
		f.Varint(1, 5);
		b.Add(zs::kSectionObjects, 99, 9, f);
		b.Add(zs::kSectionBuffs, 100, 1, f); // a section this build does not read at all (npcs until S5-3)
		std::string error;
		const std::string blob = b.Finish(MakeHeader(), error);
		zs::Blob parsed;
		TEST_ASSERT(zs::ParseBlob(blob, parsed, error));
		zs::ZoneLevelState read;
		std::vector<std::string> skipped;
		TEST_ASSERT(zs::ReadZoneLevel(parsed, read, skipped, error));
		TEST_ASSERT_EQUALS(skipped.size(), 1u);
		TEST_ASSERT(read.zone.variables == s.zone.variables);
	}

	void DigestAndSizeTest()
	{
		namespace zs = hs::zone_state;
		ScriptedZone z;
		Script(z);
		zs::ZoneLevelState s;
		z.Gather(s);
		const std::string bytes = Save(s);
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(bytes, blob, error));
		uint64 sum = 0;
		uint32 records = 0;
		for (const auto &sec : zs::SizeReport(blob)) {
			sum += sec.digest;
			records += sec.records;
		}
		TEST_ASSERT_EQUALS(sum, blob.header.state_digest);
		TEST_ASSERT_EQUALS(records, blob.header.record_count);
		// 1 zone + 1 ids + 20 spawns + 12 doors + 2 areas
		TEST_ASSERT_EQUALS(blob.header.record_count, 36u);
	}

	void DiffTest()
	{
		namespace zs = hs::zone_state;
		ScriptedZone z;
		Script(z);
		zs::ZoneLevelState a;
		z.Gather(a);
		zs::ZoneLevelState b = a;
		b.zone.variables["event_phase"] = "3";
		b.doors.begin()->second.open = true;
		b.spawns.erase(b.spawns.begin());
		zs::Blob ba;
		zs::Blob bb;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(Save(a), ba, error));
		TEST_ASSERT(zs::ParseBlob(Save(b), bb, error));
		TEST_ASSERT(zs::DiffBlobs(ba, ba).empty());
		const auto lines = zs::DiffBlobs(ba, bb);
		TEST_ASSERT_EQUALS(lines.size(), 3u);
		std::string all;
		for (const auto &l : lines) {
			all += l + "\n";
		}
		TEST_ASSERT_MSG(all.find("zone.variable.value: \"2\" -> \"3\"") != std::string::npos, all.c_str());
		TEST_ASSERT_MSG(all.find("door.open: (default) -> 1") != std::string::npos, all.c_str());
		TEST_ASSERT_MSG(all.find("only in the first") != std::string::npos, all.c_str());
		TEST_ASSERT_EQUALS(zs::DiffBlobs(ba, bb, 1).size(), 2u);
	}
};
