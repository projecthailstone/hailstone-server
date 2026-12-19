#pragma once

// Quest timers in the zone state (common/zone_state/quest_records.h, docs/server/zone-state.md 3.9, 5.2 section 18;
// slice S5-7). The quest manager keys its timers by the owner's entity uid; a saved set is written per owner, read back
// in another process (another clock) and saved again with equal bytes; a running timer fires once, on time, against
// the new clock; a paused one keeps its frozen time; the queued signals keep their order. Then the owner pairing at a
// load (uid, then character id, then encounter name), the rule for live owners the state does not name, and malformed
// records.

#include "common/timer.h"
#include "common/zone_state/format.h"
#include "common/zone_state/quest_records.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <map>
#include <string>
#include <vector>
#include <utility>

extern thread_local uint32 current_time; // common/timer.cpp: the process clock

class ZoneStateQuestTimerTest : public Test::Suite {
public:
	ZoneStateQuestTimerTest()
	{
		TEST_ADD(ZoneStateQuestTimerTest::RoundTripTest);
		TEST_ADD(ZoneStateQuestTimerTest::FiresOnceOnTimeTest);
		TEST_ADD(ZoneStateQuestTimerTest::OrderKeptTest);
		TEST_ADD(ZoneStateQuestTimerTest::NothingWrittenWhenIdleTest);
		TEST_ADD(ZoneStateQuestTimerTest::PlanByUidTest);
		TEST_ADD(ZoneStateQuestTimerTest::PlanFallbacksTest);
		TEST_ADD(ZoneStateQuestTimerTest::PlanUidNotStolenTest);
		TEST_ADD(ZoneStateQuestTimerTest::PlanUnnamedTest);
		TEST_ADD(ZoneStateQuestTimerTest::ListsReKeyedNpcTest);
		TEST_ADD(ZoneStateQuestTimerTest::ListsClearedAndKeptTest);
		TEST_ADD(ZoneStateQuestTimerTest::ListsPlayerAndEncounterTest);
		TEST_ADD(ZoneStateQuestTimerTest::MalformedRefusedTest);
		TEST_ADD(ZoneStateQuestTimerTest::SchemaTest);
	}

private:
	using QuestState = hs::zone_state::QuestState;

	static constexpr uint64 kNpcUid = 0x0000000700000011ull;
	static constexpr uint64 kPcUid  = 0x0000000700000012ull;
	static constexpr uint64 kEncUid = 0x0000000700000013ull;

	static hs::zone_state::Header MakeHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 4;
		h.seq     = 99;
		return h;
	}

	static std::string Save(const QuestState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddQuest(b, s);
		std::string error;
		return b.Finish(MakeHeader(), error);
	}

	static std::string SaveRaw(uint64 uid, uint32 kind, const hs::zone_state::Fields &f)
	{
		hs::zone_state::StateBuilder b;
		b.Add(hs::zone_state::kSectionQuest, uid, kind, f);
		std::string error;
		return b.Finish(MakeHeader(), error);
	}

	static bool Load(const std::string &bytes, QuestState &out, std::vector<std::string> &skipped, std::string &error)
	{
		hs::zone_state::Blob blob;
		return hs::zone_state::ParseBlob(bytes, blob, error) && hs::zone_state::ReadQuest(blob, out, skipped, error);
	}

	// A zone's quest manager as the zone keeps it: an NPC with two timers (eq.set_timer on spawn), a player with a
	// player-script timer and one paused, an encounter with a timer and one paused, two queued signals. Clock 1,000,000.
	static QuestState Scripted(Timer &npc_say, Timer &npc_depop, Timer &pc, Timer &enc, Timer &sig1, Timer &sig2)
	{
		current_time = 1000000;
		npc_say   = Timer(20000);
		npc_depop = Timer(600000);
		pc        = Timer(6000);
		enc       = Timer(1000);
		sig1      = Timer(3000);
		sig2      = Timer(0); // eq.signal with no wait: due at the next check
		current_time += 250;

		QuestState s;
		auto &n = s.owners[kNpcUid];
		n.entity_id = 412;
		n.timers    = {{"say", npc_say.SaveState()}, {"depop", npc_depop.SaveState()}};
		auto &p = s.owners[kPcUid];
		p.entity_id    = 3;
		p.character_id = 501;
		p.timers       = {{"buff_check", pc.SaveState()}};
		p.paused       = {{"ritual", 41000}};
		auto &e = s.owners[kEncUid];
		e.entity_id = 9;
		e.encounter = "omm";
		e.timers    = {{"phase", enc.SaveState()}};
		e.paused    = {{"adds", 0}, {"banish", 12000}};
		s.signals = {{202042, 7, sig1.SaveState()}, {202043, 0, sig2.SaveState()}};
		return s;
	}

	// -----------------------------------------------------------------------------------------------------------------

	// Saved, read back in another process and saved again: equal state, equal bytes; every timer means the same.
	void RoundTripTest()
	{
		Timer a, b, c, d, e, f;
		const QuestState s = Scripted(a, b, c, d, e, f);
		const std::string bytes = Save(s);
		TEST_ASSERT(!bytes.empty());

		current_time = 77; // another process, its clock just started
		QuestState read;
		std::vector<std::string> skipped;
		std::string error;
		TEST_ASSERT_MSG(Load(bytes, read, skipped, error), error.c_str());
		TEST_ASSERT(skipped.empty());
		TEST_ASSERT(read == s);
		TEST_ASSERT(Save(read) == bytes);

		const auto &say = read.owners.at(kNpcUid).timers[0];
		TEST_ASSERT_EQUALS(say.name, std::string("say"));
		TEST_ASSERT(say.timer.enabled);
		TEST_ASSERT_EQUALS(say.timer.remaining_ms, 19750);
		TEST_ASSERT_EQUALS(say.timer.period_ms, 20000u);
		TEST_ASSERT_EQUALS(read.owners.at(kPcUid).character_id, 501u);
		TEST_ASSERT_EQUALS(read.owners.at(kPcUid).paused[0].remaining_ms, 41000u);
		TEST_ASSERT_EQUALS(read.owners.at(kEncUid).encounter, std::string("omm"));
		TEST_ASSERT_EQUALS(read.signals[0].npc_id, 202042);
		TEST_ASSERT_EQUALS(read.signals[0].signal_id, 7);
		TEST_ASSERT(read.signals[1].timer.remaining_ms <= 0); // the zero-wait signal is still due
	}

	// The live test's case: a quest timer with 20 s left, saved, the zone restarted (a new clock that wraps on the
	// way), loaded: it fires once at the right time, and again a period later (eq.set_timer repeats until stopped).
	void FiresOnceOnTimeTest()
	{
		current_time = 5000000;
		Timer t(30000);
		t.Start(30000, false); // QuestManager::QuestTimer
		current_time += 10000; // 20 s left
		QuestState s;
		s.owners[kNpcUid].entity_id = 40;
		s.owners[kNpcUid].timers.push_back({"zs_quest_fire", t.SaveState()});
		const std::string bytes = Save(s);

		current_time = 0xFFFFFFFFu - 5000; // the restarted zone's clock wraps 5 s into the wait
		QuestState read;
		std::vector<std::string> skipped;
		std::string error;
		TEST_ASSERT_MSG(Load(bytes, read, skipped, error), error.c_str());
		Timer u(0);
		u.Start(0, false);
		u.LoadState(read.owners.at(kNpcUid).timers[0].timer);
		TEST_ASSERT_EQUALS(u.GetRemainingTime(), 20000u);
		current_time += 19999;
		TEST_ASSERT(!u.Check());
		current_time += 2;
		TEST_ASSERT(u.Check());
		TEST_ASSERT(!u.Check()); // once
		TEST_ASSERT_EQUALS(u.GetRemainingTime(), 30000u);

		// A timer past due when saved (the zone was saved between its due time and its check) fires at the first check.
		current_time = 1000;
		Timer late(100);
		late.Start(100, false);
		current_time += 300;
		QuestState l;
		l.owners[kNpcUid].timers.push_back({"late", late.SaveState()});
		QuestState lr;
		TEST_ASSERT(Load(Save(l), lr, skipped, error));
		current_time = 123;
		Timer v(0);
		v.LoadState(lr.owners.at(kNpcUid).timers[0].timer);
		TEST_ASSERT(v.Check());
	}

	// An owner's timers keep the order the quest manager checks them in, and the signals keep their queue order (the
	// order they are sent in a tick).
	void OrderKeptTest()
	{
		current_time = 10;
		QuestState s;
		for (const char *n : {"zeta", "alpha", "mid"}) {
			s.owners[kNpcUid].timers.push_back({n, Timer(1000).SaveState()});
		}
		for (int i = 5; i > 0; --i) {
			s.signals.push_back({100 + i, i, Timer(100 * i).SaveState()});
		}
		QuestState read;
		std::vector<std::string> skipped;
		std::string error;
		TEST_ASSERT(Load(Save(s), read, skipped, error));
		const auto &t = read.owners.at(kNpcUid).timers;
		TEST_ASSERT_EQUALS(t.size(), 3u);
		TEST_ASSERT_EQUALS(t[0].name, std::string("zeta"));
		TEST_ASSERT_EQUALS(t[1].name, std::string("alpha"));
		TEST_ASSERT_EQUALS(t[2].name, std::string("mid"));
		TEST_ASSERT_EQUALS(read.signals.size(), 5u);
		TEST_ASSERT_EQUALS(read.signals[0].npc_id, 105);
		TEST_ASSERT_EQUALS(read.signals[4].npc_id, 101);
	}

	// A zone with no quest timers writes no quest record; an owner whose timers all stopped is not written.
	void NothingWrittenWhenIdleTest()
	{
		namespace zs = hs::zone_state;
		QuestState s;
		s.owners[kNpcUid].entity_id = 5; // no timers left
		const std::string bytes = Save(s);
		zs::Blob blob;
		std::string error;
		TEST_ASSERT(zs::ParseBlob(bytes, blob, error));
		TEST_ASSERT_EQUALS(blob.header.record_count, 0u);
		QuestState read;
		std::vector<std::string> skipped;
		TEST_ASSERT(zs::ReadQuest(blob, read, skipped, error));
		TEST_ASSERT(read == QuestState{});
	}

	// -----------------------------------------------------------------------------------------------------------------
	// The owner pairing at a load.

	static hs::zone_state::QuestOwnerLive Live(uint64 uid, uint16 id, uint32 cid = 0, std::string enc = {},
		bool has = false, bool keep = false)
	{
		hs::zone_state::QuestOwnerLive l;
		l.uid          = uid;
		l.entity_id    = id;
		l.character_id = cid;
		l.encounter    = std::move(enc);
		l.has_timers   = has;
		l.keep_unnamed = keep;
		return l;
	}

	// The same boot's state (verify, a load in place) or an NPC the entity load gave its saved uid: paired by uid.
	void PlanByUidTest()
	{
		namespace zs = hs::zone_state;
		Timer a, b, c, d, e, f;
		const QuestState s = Scripted(a, b, c, d, e, f);
		const std::vector<zs::QuestOwnerLive> live = {
			Live(kNpcUid, 412, 0, {}, true), Live(kPcUid, 3, 501, {}, true, true), Live(kEncUid, 9, 0, "omm", true),
			Live(0x0000000700000099ull, 50), // no timers here, none in the state
		};
		const auto plan = zs::PlanQuestOwners(live, s.owners);
		TEST_ASSERT_EQUALS(plan.pairs.size(), 3u);
		TEST_ASSERT(plan.dropped.empty());
		TEST_ASSERT(plan.cleared.empty());
		TEST_ASSERT(plan.kept.empty());
		for (const auto &p : plan.pairs) {
			TEST_ASSERT(p.by == zs::QuestOwnerBy::kUid);
			TEST_ASSERT_EQUALS(live[p.live].uid, p.record_uid);
		}
	}

	// A new boot (a restart, another process): a player is found by character id, an encounter by name, both with new
	// uids; an owner nobody here is (a pet, a player not zoned in) is dropped.
	void PlanFallbacksTest()
	{
		namespace zs = hs::zone_state;
		Timer a, b, c, d, e, f;
		QuestState s = Scripted(a, b, c, d, e, f);
		s.owners[0x0000000700000020ull].entity_id = 77; // a pet: not carried until S5-5
		s.owners[0x0000000700000020ull].timers.push_back({"x", Timer(5).SaveState()});
		const std::vector<zs::QuestOwnerLive> live = {
			Live(0x0000000900000001ull, 1, 501), // the player, zoned into the restarted zone
			Live(0x0000000900000002ull, 2, 0, "omm"),
			Live(kNpcUid, 412), // the NPC the entity load gave its saved uid
		};
		const auto plan = zs::PlanQuestOwners(live, s.owners);
		TEST_ASSERT_EQUALS(plan.pairs.size(), 3u);
		std::map<uint64, zs::QuestOwnerPlan::Pair> by;
		for (const auto &p : plan.pairs) {
			by[p.record_uid] = p;
		}
		TEST_ASSERT(by.at(kNpcUid).by == zs::QuestOwnerBy::kUid);
		TEST_ASSERT_EQUALS(by.at(kNpcUid).live, 2u);
		TEST_ASSERT(by.at(kPcUid).by == zs::QuestOwnerBy::kCharacter);
		TEST_ASSERT_EQUALS(by.at(kPcUid).live, 0u);
		TEST_ASSERT(by.at(kEncUid).by == zs::QuestOwnerBy::kEncounter);
		TEST_ASSERT_EQUALS(by.at(kEncUid).live, 1u);
		TEST_ASSERT_EQUALS(plan.dropped.size(), 1u);
		TEST_ASSERT_EQUALS(plan.dropped[0], 0x0000000700000020ull);
	}

	// A live mob that is one record's by uid is not taken first by another record's character id or encounter name; a
	// live mob pairs once.
	void PlanUidNotStolenTest()
	{
		namespace zs = hs::zone_state;
		std::map<uint64, hs::zone_state::QuestOwnerRecord> records;
		records[0x10].encounter = "omm";    // an older encounter of the same name
		records[0x20].encounter = "omm";    // the live encounter's own record
		records[0x05].character_id = 501;   // a player's record from before a relog
		records[0x30].character_id = 501;   // the live player's own record
		const std::vector<zs::QuestOwnerLive> live = {Live(0x20, 2, 0, "omm"), Live(0x30, 3, 501)};
		const auto plan = zs::PlanQuestOwners(live, records);
		std::map<uint64, size_t> got;
		for (const auto &p : plan.pairs) {
			TEST_ASSERT(p.by == zs::QuestOwnerBy::kUid);
			got[p.record_uid] = p.live;
		}
		TEST_ASSERT_EQUALS(got.size(), 2u);
		TEST_ASSERT_EQUALS(got.at(0x20), 0u);
		TEST_ASSERT_EQUALS(got.at(0x30), 1u);
		TEST_ASSERT_EQUALS(plan.dropped.size(), 2u);
		TEST_ASSERT_EQUALS(plan.dropped[0], 0x05ull);
		TEST_ASSERT_EQUALS(plan.dropped[1], 0x10ull);
	}

	// Live owners with timers the state does not name: an NPC or encounter (carried) loses them, the state had none; a
	// player, pet, bot or merc (not carried yet) keeps them.
	void PlanUnnamedTest()
	{
		namespace zs = hs::zone_state;
		const std::map<uint64, zs::QuestOwnerRecord> none;
		const std::vector<zs::QuestOwnerLive> live = {
			Live(1, 1, 0, {}, true), Live(2, 2, 600, {}, true, true), Live(3, 3, 0, "omm", true), Live(4, 4),
		};
		const auto plan = zs::PlanQuestOwners(live, none);
		TEST_ASSERT(plan.pairs.empty());
		TEST_ASSERT_EQUALS(plan.cleared.size(), 2u);
		TEST_ASSERT_EQUALS(plan.cleared[0], 0u);
		TEST_ASSERT_EQUALS(plan.cleared[1], 2u);
		TEST_ASSERT_EQUALS(plan.kept.size(), 1u);
		TEST_ASSERT_EQUALS(plan.kept[0], 1u);
	}

	// -----------------------------------------------------------------------------------------------------------------
	// The list surgery of a load (PlanQuestLists, what QuestManager::ApplyZoneState does to its lists). Lists here
	// mirror the quest manager's: a running timer is (its key, its mob's uid now, name), a paused one (its key, name).

	struct Running {
		uint64      key;
		uint64      mob_uid; // 0: its mob is gone
		std::string name;
	};
	struct Paused {
		uint64      key;
		std::string name;
	};
	using Keyed = std::vector<std::pair<uint64, std::string>>;

	// Runs the plan and applies it the way ApplyZoneState does: re-key or erase the running timers, erase the paused
	// ones not kept, then add each paired record's timers under its live owner's uid. Returns the two lists as
	// (key, name), running first.
	static std::pair<Keyed, Keyed> ApplyLists(const std::vector<hs::zone_state::QuestOwnerLive> &live,
		const std::vector<Running> &running, const std::vector<Paused> &paused,
		const std::map<uint64, hs::zone_state::QuestOwnerRecord> &records, hs::zone_state::QuestListsPlan &plan)
	{
		std::vector<uint64> mob_uids, paused_keys;
		for (const auto &r : running) {
			mob_uids.push_back(r.mob_uid);
		}
		for (const auto &p : paused) {
			paused_keys.push_back(p.key);
		}
		plan = hs::zone_state::PlanQuestLists(live, mob_uids, paused_keys, records);
		std::pair<Keyed, Keyed> out;
		for (size_t i = 0; i < running.size(); ++i) {
			if (plan.running_key[i]) {
				out.first.push_back({plan.running_key[i], running[i].name});
			}
		}
		for (size_t i = 0; i < paused.size(); ++i) {
			if (plan.keep_paused[i]) {
				out.second.push_back({paused[i].key, paused[i].name});
			}
		}
		for (const auto &p : plan.owners.pairs) {
			const auto &r = records.at(p.record_uid);
			for (const auto &t : r.timers) {
				out.first.push_back({live[p.live].uid, t.name});
			}
			for (const auto &t : r.paused) {
				out.second.push_back({live[p.live].uid, t.name});
			}
		}
		return out;
	}

	static hs::zone_state::QuestOwnerRecord Record(std::vector<std::string> timers, std::vector<std::string> paused,
		uint32 cid = 0, std::string enc = {})
	{
		hs::zone_state::QuestOwnerRecord r;
		r.character_id = cid;
		r.encounter    = std::move(enc);
		for (auto &t : timers) {
			r.timers.push_back({std::move(t), Timer(5000).SaveState()});
		}
		for (auto &p : paused) {
			r.paused.push_back({std::move(p), 1234});
		}
		return r;
	}

	// An NPC the entity load paired by spawn and gave its saved uid: its running timers were filed under its old uid,
	// its mob's uid is now the saved one; its paused timer is under the old uid, which no mob holds now. The record
	// decides: the running timers it had go, the orphaned paused one goes, the record's timers come under the new uid.
	// A running timer whose mob is gone goes too.
	void ListsReKeyedNpcTest()
	{
		namespace zs = hs::zone_state;
		constexpr uint64 kOld = 0x0000000900000055ull;
		const std::vector<zs::QuestOwnerLive> live = {Live(kNpcUid, 412)};
		const std::vector<Running> running = {
			{kOld, kNpcUid, "live_a"}, {0x0000000900000077ull, 0, "gone"}, {kOld, kNpcUid, "live_b"},
		};
		const std::vector<Paused> paused = {{kOld, "live_p"}};
		std::map<uint64, zs::QuestOwnerRecord> records;
		records[kNpcUid] = Record({"saved_a", "saved_b"}, {"saved_p"});
		zs::QuestListsPlan plan;
		const auto [r, p] = ApplyLists(live, running, paused, records, plan);
		TEST_ASSERT_EQUALS(plan.owners.pairs.size(), 1u);
		TEST_ASSERT(plan.owners.pairs[0].by == zs::QuestOwnerBy::kUid);
		TEST_ASSERT(plan.owners.cleared.empty());
		TEST_ASSERT(r == Keyed({{kNpcUid, "saved_a"}, {kNpcUid, "saved_b"}}));
		TEST_ASSERT(p == Keyed({{kNpcUid, "saved_p"}}));

		// Re-keyed with no paused timer of its own and the record holding none: what it had still goes (the record is
		// the truth), and nothing paused is left under either uid.
		records[kNpcUid] = Record({"saved_a"}, {});
		const auto [r2, p2] = ApplyLists(live, running, {}, records, plan);
		TEST_ASSERT(r2 == Keyed({{kNpcUid, "saved_a"}}));
		TEST_ASSERT(p2.empty());
	}

	// No record for a live owner with timers: a carried NPC or an encounter loses them (cleared, the state had none),
	// an owner of a kind the state does not carry (keep_unnamed: a player, a pet, a swarm pet, a bot) keeps both its
	// running and its paused timers under their keys. An owner with none is neither.
	void ListsClearedAndKeptTest()
	{
		namespace zs = hs::zone_state;
		const std::vector<zs::QuestOwnerLive> live = {
			Live(0x11, 1),                       // a carried NPC with timers, not in the state
			Live(0x12, 2, 0, {}, false, true),   // a swarm pet (not carried) with timers
			Live(0x13, 3, 0, "omm"),             // an encounter with a paused timer only
			Live(0x14, 4, 700, {}, false, true), // a player with a paused timer only
			Live(0x15, 5),                       // an NPC with none
		};
		const std::vector<Running> running = {{0x11, 0x11, "npc"}, {0x12, 0x12, "swarm"}};
		const std::vector<Paused> paused = {{0x13, "enc_p"}, {0x14, "pc_p"}, {0x11, "npc_p"}};
		zs::QuestListsPlan plan;
		const auto [r, p] = ApplyLists(live, running, paused, {}, plan);
		TEST_ASSERT(plan.owners.pairs.empty());
		TEST_ASSERT(plan.owners.cleared == std::vector<size_t>({0, 2}));
		TEST_ASSERT(plan.owners.kept == std::vector<size_t>({1, 3}));
		TEST_ASSERT(r == Keyed({{0x12, "swarm"}}));
		TEST_ASSERT(p == Keyed({{0x14, "pc_p"}}));
	}

	// A new boot: a player found by character id and an encounter by name, each with new uids and timers of their own
	// (set since this boot: EVENT_ENTERZONE, the encounter's registration). Their records replace those; a saved owner
	// nobody is (a pet before S5-5) is dropped; another live NPC with its own record is untouched by them.
	void ListsPlayerAndEncounterTest()
	{
		namespace zs = hs::zone_state;
		constexpr uint64 kPcNow = 0x0000000900000001ull, kEncNow = 0x0000000900000002ull;
		const std::vector<zs::QuestOwnerLive> live = {
			Live(kPcNow, 1, 501, {}, false, true), Live(kEncNow, 2, 0, "omm"), Live(kNpcUid, 412),
		};
		const std::vector<Running> running = {{kPcNow, kPcNow, "enter"}, {kEncNow, kEncNow, "reg"}};
		const std::vector<Paused> paused = {{kPcNow, "enter_p"}};
		std::map<uint64, zs::QuestOwnerRecord> records;
		records[kPcUid]  = Record({"pc"}, {"pc_p"}, 501);
		records[kEncUid] = Record({"enc"}, {}, 0, "omm");
		records[kNpcUid] = Record({"npc"}, {});
		records[0x0000000700000020ull] = Record({"pet"}, {});
		zs::QuestListsPlan plan;
		const auto [r, p] = ApplyLists(live, running, paused, records, plan);
		TEST_ASSERT_EQUALS(plan.owners.pairs.size(), 3u);
		TEST_ASSERT(plan.owners.dropped == std::vector<uint64>({0x0000000700000020ull}));
		TEST_ASSERT(plan.owners.cleared.empty());
		std::map<uint64, zs::QuestOwnerBy> by;
		for (const auto &x : plan.owners.pairs) {
			by[x.record_uid] = x.by;
		}
		TEST_ASSERT(by.at(kPcUid) == zs::QuestOwnerBy::kCharacter);
		TEST_ASSERT(by.at(kEncUid) == zs::QuestOwnerBy::kEncounter);
		TEST_ASSERT(by.at(kNpcUid) == zs::QuestOwnerBy::kUid);
		// Pairs come in record uid order: kNpcUid (0x11), kPcUid (0x12), kEncUid (0x13).
		TEST_ASSERT(r == Keyed({{kNpcUid, "npc"}, {kPcNow, "pc"}, {kEncNow, "enc"}}));
		TEST_ASSERT(p == Keyed({{kPcNow, "pc_p"}}));
	}

	// -----------------------------------------------------------------------------------------------------------------

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		std::vector<std::string> skipped;
		std::string error;
		QuestState out;
		zs::QuestOwnerRecord r;
		r.timers.push_back({"t", Timer(5).SaveState()});

		// An owner's uid is an entity uid, never a content uid.
		TEST_ASSERT(!Load(SaveRaw(zs::ContentUid(zs::kKindQuestOwner, 5), zs::kKindQuestOwner, zs::EncodeQuestOwner(r)),
			out, skipped, error));

		// The signal record lives at its one uid.
		const std::vector<zs::QuestSignalRecord> sig = {{1, 2, Timer(5).SaveState()}};
		error.clear();
		TEST_ASSERT(!Load(SaveRaw(77, zs::kKindQuestSignals, zs::EncodeQuestSignals(sig)), out, skipped, error));
		TEST_ASSERT(Load(SaveRaw(zs::kQuestSignalsUid, zs::kKindQuestSignals, zs::EncodeQuestSignals(sig)), out,
			skipped, error));

		// A quest timer without its timer record.
		{
			zs::Fields e;
			e.Bytes(zs::kTagQuestTimerName, "lost");
			zs::NestedList l;
			l.Add(zs::kKindQuestTimer, e);
			zs::Fields f;
			f.Nested(zs::kTagQuestOwnerTimers, l);
			error.clear();
			TEST_ASSERT(!Load(SaveRaw(kNpcUid, zs::kKindQuestOwner, f), out, skipped, error));
			TEST_ASSERT(!error.empty());
		}
		// A list of the wrong nested kind.
		{
			zs::Fields e;
			e.Bytes(zs::kTagQuestPausedName, "p");
			zs::NestedList l;
			l.Add(zs::kKindQuestPaused, e);
			zs::Fields f;
			f.Nested(zs::kTagQuestOwnerTimers, l);
			TEST_ASSERT(!Load(SaveRaw(kNpcUid, zs::kKindQuestOwner, f), out, skipped, error));
		}
		// A field of the wrong wire type.
		{
			zs::Fields f;
			f.Bytes(zs::kTagQuestOwnerEntityId, "12");
			TEST_ASSERT(!Load(SaveRaw(kNpcUid, zs::kKindQuestOwner, f), out, skipped, error));
		}
		// A kind this build does not know is skipped and named.
		skipped.clear();
		zs::Fields unknown;
		unknown.Varint(1, 5);
		TEST_ASSERT(Load(SaveRaw(kNpcUid, 9, unknown), out, skipped, error));
		TEST_ASSERT_EQUALS(skipped.size(), 1u);
		TEST_ASSERT(out == QuestState{});
	}

	// Section 18 is required (not droppable) and every tag has its lock name.
	void SchemaTest()
	{
		namespace zs = hs::zone_state;
		const zs::SectionDef *d = zs::FindSection(zs::kSectionQuest);
		TEST_ASSERT(d != nullptr);
		TEST_ASSERT(!d->droppable);
		TEST_ASSERT_EQUALS(zs::TagName(zs::kSectionQuest, zs::kKindQuestOwner, zs::kTagQuestOwnerTimers),
			std::string("quest_owner.timers"));
		TEST_ASSERT_EQUALS(zs::TagName(zs::kSectionQuest, zs::kKindQuestTimer, zs::kTagQuestTimerName),
			std::string("quest_timer.name"));
		TEST_ASSERT_EQUALS(zs::TagName(zs::kSectionQuest, zs::kKindQuestSignal, zs::kTagQuestSignalTimer),
			std::string("quest_signal.timer"));
		TEST_ASSERT(zs::kQuestSignalsUid & zs::kContentUidBit);
	}
};
