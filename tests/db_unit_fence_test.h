#pragma once

// Slice W5-5c (docs/server/world-ha.md 6.4, 16): the unit fence at commit, Hailstorm:UnitMode 2.
//
// DbUnitFenceTest runs DBcore against a scripted connection (the statement hook records each statement and answers
// with an error number; the answer hook gives the fence's statements their rows changed and result rows) with a test
// fence standing in for the zone (zone/zone_fence.cpp). It checks: a held participant's lease update and sequence read
// run just before COMMIT, and the new sequences reach the fence after it; a lease that is no longer this session's
// (the update changes no row) rolls back every write of that unit; in a tick with five autosaves where one
// character's lease was moved away, the other four commit; a full Save bumps save_seq too; a character not loaded here
// commits only when no live lease holds it (or the live one is this zone's own lease, given up a moment ago); a
// character loaded without a lease is not fenced; the fence is off below UnitMode 2 (On false); a statement error in
// the fence rolls back; a unit that wrote nothing is not fenced; a corpse write makes its zone a participant, not its
// owner, and a failed zone check rolls back. The zone's lease book (common/hs_fence_book.h, scripted hooks): held, no
// lease and not here; drops by a wrong token; the 60 s window of a lease this zone gave up, only for its own holder and
// epoch; a ghost's retired token is not one; and the ghost hand-over's order (the ghost save fenced and committed on
// the old token before the retire; the other way round it is refused).
//
// DbUnitFenceLiveTest does the same against MariaDB, with hs_character_online and hs_holders made in a test schema.
// Off unless HS_TEST_DB=1 and HS_TEST_DB_SCHEMA name one (utils/cluster/smoke/w5_5c_db_fence.sh makes and drops it).

#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/hs_db_unit.h"
#include "common/hs_fence_book.h"
#include "common/hs_lease.h"
#include "cppunit/cpptest.h"

#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

extern const EQEmuConfig* Config;

// The zone's side, scripted.
struct TestFence : hs::db::Fence {
	bool                                       on = true;
	std::map<uint32, hs::db::HeldLease>        held;     // missing: NotHere
	std::set<uint64>                           released; // tokens OwnReleased accepts
	bool                                       zone_ok = true;
	std::vector<std::pair<uint32, uint32>>     zones_checked;
	std::vector<hs::db::FenceSeq>              committed;

	bool On() override { return on; }
	hs::db::HeldLease Held(uint32 cid) override
	{
		auto it = held.find(cid);
		return it == held.end() ? hs::db::HeldLease{} : it->second;
	}
	bool OwnReleased(uint32, std::string_view, uint64, uint64 token) override { return released.count(token) != 0; }
	bool CheckZone(hs::db::FenceConnection&, uint32 zone_id, uint32 instance_id, std::string& why) override
	{
		zones_checked.emplace_back(zone_id, instance_id);
		if (!zone_ok) {
			why = "the zone's epoch moved";
		}
		return zone_ok;
	}
	void Committed(uint32 cid, uint64 token, uint64 unit_seq, uint64 save_seq) override
	{
		committed.push_back({cid, token, unit_seq, save_seq});
	}

	void Hold(uint32 cid, const std::string& holder, uint64 epoch, uint64 token)
	{
		hs::db::HeldLease h;
		h.kind         = hs::db::HeldLease::Kind::Held;
		h.holder_id    = holder;
		h.holder_epoch = epoch;
		h.lease_token  = token;
		held[cid]      = h;
	}
	void NoLease(uint32 cid)
	{
		hs::db::HeldLease h;
		h.kind    = hs::db::HeldLease::Kind::NoLease;
		held[cid] = h;
	}
};

// The zone's lease book (common/hs_fence_book.h) with scripted hooks in place of the zone's (zone/zone_fence.cpp).
struct ScriptedBook : hs::db::FenceBook {
	HolderInfo       holder{"zone-a", 3};
	std::set<uint32> loaded_without_lease;
	uint64           now = 1000000;

	bool On() override { return true; }
	HolderInfo Holder() override { return holder; }
	bool LoadedWithoutLease(uint32 cid) override { return loaded_without_lease.count(cid) != 0; }
	uint64 NowMs() override { return now; }
};

// Installs a fence on this thread for a scope.
struct FenceOn {
	explicit FenceOn(hs::db::Fence* f) { hs::db::SetFence(f); }
	~FenceOn() { hs::db::SetFence(nullptr); }
};

class DbUnitFenceTest : public Test::Suite {
public:
	DbUnitFenceTest()
	{
		TEST_ADD(DbUnitFenceTest::SqlTest);
		TEST_ADD(DbUnitFenceTest::HeldCommitTest);
		TEST_ADD(DbUnitFenceTest::FenceFailRollsBackTest);
		TEST_ADD(DbUnitFenceTest::FiveAutosavesTest);
		TEST_ADD(DbUnitFenceTest::FullSaveTest);
		TEST_ADD(DbUnitFenceTest::OfflineTest);
		TEST_ADD(DbUnitFenceTest::NoLeaseAndOffTest);
		TEST_ADD(DbUnitFenceTest::ErrorTest);
		TEST_ADD(DbUnitFenceTest::NotBegunTest);
		TEST_ADD(DbUnitFenceTest::ZoneParticipantTest);
		TEST_ADD(DbUnitFenceTest::OutsideUnitSegmentsTest);
		TEST_ADD(DbUnitFenceTest::BookTest);
		TEST_ADD(DbUnitFenceTest::GhostHandOverTest);
	}

private:
	// Statements go to `sent`; one starting with a key of `fail` gets that error. The fence's statements get
	// `affected` (by character id in the statement, default 1) and `rows` (by statement prefix).
	struct Fake : DBcore {
		std::vector<std::string>                       sent;
		std::vector<std::pair<std::string, uint32>>    fail;
		std::map<uint32, uint64>                       affected; // UPDATE hs_character_online for this character
		std::vector<std::pair<std::string, std::vector<hs::db::FenceRow>>> rows;
		Fake()
		{
			SetStatementHookForTest([this](std::string_view q) -> uint32 {
				sent.emplace_back(q);
				for (const auto& [prefix, e] : fail) {
					if (q.find(prefix) != std::string_view::npos) {
						return e;
					}
				}
				return 0;
			});
			SetAnswerHookForTest([this](std::string_view q) {
				DBcore::TestAnswer a;
				for (const auto& [cid, n] : affected) {
					if (q.find("`character_id` = " + std::to_string(cid) + " ") != std::string_view::npos) {
						a.affected = n;
					}
				}
				for (const auto& [prefix, r] : rows) {
					if (q.substr(0, prefix.size()) == prefix) {
						a.rows = r;
					}
				}
				return a;
			});
		}
		size_t Count(const std::string& s) const
		{
			size_t n = 0;
			for (const auto& q : sent) {
				n += q == s;
			}
			return n;
		}
		size_t CountPrefix(const std::string& p) const
		{
			size_t n = 0;
			for (const auto& q : sent) {
				n += q.compare(0, p.size(), p) == 0;
			}
			return n;
		}
		bool Has(const std::string& s) const { return Count(s) > 0; }
	};

	static hs::db::FenceRow Row(std::initializer_list<const char*> v)
	{
		hs::db::FenceRow r;
		for (auto s : v) {
			r.push_back(s ? std::optional<std::string>(s) : std::nullopt);
		}
		return r;
	}

	static void Reset() { hs::db::Stats() = hs::db::UnitStats{}; }

	void SqlTest()
	{
		const auto held = hs::db::FenceHeldSql("zonehost-a", 7, 42, 0xabc, false);
		TEST_ASSERT(held.find("UPDATE `hs_character_online` SET `updated_at` = NOW(3), `unit_seq` = `unit_seq` + 1 ") == 0);
		TEST_ASSERT(held.find("save_seq") == std::string::npos);
		TEST_ASSERT(held.find("`character_id` = 42 AND `state` = 1 AND `holder_id` = 'zonehost-a' AND `holder_epoch` = 7 "
		                      "AND `lease_token` = 2748") != std::string::npos);
		const auto full = hs::db::FenceHeldSql("zonehost-a", 7, 42, 1, true);
		TEST_ASSERT(full.find("`save_seq` = `save_seq` + 1") != std::string::npos);
		TEST_ASSERT(hs::db::ClassifyStatement(held) == hs::db::StatementKind::Write);
		const auto off = hs::db::FenceOfflineSql(42, 15);
		TEST_ASSERT(off.find("c.`character_id` = 42 AND c.`state` = 1 FOR UPDATE") != std::string::npos);
		TEST_ASSERT(off.find("INTERVAL 15 SECOND") != std::string::npos);
		TEST_ASSERT(hs::db::ClassifyStatement(off) == hs::db::StatementKind::LockingRead);
		TEST_ASSERT(hs::db::FenceSeqSql(42).find("WHERE `character_id` = 42") != std::string::npos);
	}

	// A held participant: the lease update and the sequence read run after the unit's writes and before COMMIT; the
	// new values reach the fence once it has committed.
	void HeldCommitTest()
	{
		Reset();
		TestFence f;
		f.Hold(7, "zone-a", 3, 0x77);
		FenceOn on(&f);
		Fake db;
		db.rows.push_back({"SELECT `unit_seq`", {Row({"12", "4"})}});
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OP_MoveItem", 7);
			db.QueryDatabase("UPDATE inventory SET slot_id = 2 WHERE character_id = 7");
			o = u.Close();
		}
		TEST_ASSERT(o.committed && !o.failed && !o.fence_failed);
		TEST_ASSERT_EQUALS(o.fenced, (uint32) 1);
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 5);
		TEST_ASSERT_EQUALS(db.sent[0], std::string("START TRANSACTION"));
		TEST_ASSERT(db.sent[1].find("UPDATE inventory") == 0);
		TEST_ASSERT_EQUALS(db.sent[2], hs::db::FenceHeldSql("zone-a", 3, 7, 0x77, false));
		TEST_ASSERT_EQUALS(db.sent[3], hs::db::FenceSeqSql(7));
		TEST_ASSERT_EQUALS(db.sent[4], std::string("COMMIT"));
		TEST_ASSERT_EQUALS(f.committed.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(f.committed[0].character_id, (uint32) 7);
		TEST_ASSERT_EQUALS(f.committed[0].lease_token, (uint64) 0x77);
		TEST_ASSERT_EQUALS(f.committed[0].unit_seq, (uint64) 12);
		TEST_ASSERT_EQUALS(f.committed[0].save_seq, (uint64) 4);
		TEST_ASSERT_EQUALS(hs::db::Stats().fence_checks, (uint64) 1);
		TEST_ASSERT_EQUALS(hs::db::Stats().fence_failed, (uint64) 0);

		// a trade: both traders are participants, each fenced on its own lease
		f.Hold(8, "zone-a", 3, 0x88);
		Fake db2;
		{
			hs::db::UnitScope u(db2, "OP_TradeAcceptClick", 7);
			db2.QueryDatabase("UPDATE inventory SET character_id = 8");
			TEST_ASSERT(hs::db::Touch(8));
			o = u.Close();
		}
		TEST_ASSERT(o.committed);
		TEST_ASSERT_EQUALS(o.fenced, (uint32) 2);
		TEST_ASSERT_EQUALS(db2.CountPrefix("UPDATE `hs_character_online`"), (size_t) 2);
	}

	// A lease that moved (MoveLeases, a takeover, a second login): the update changes no row, and every write of the
	// unit is rolled back.
	void FenceFailRollsBackTest()
	{
		Reset();
		TestFence f;
		f.Hold(7, "zone-a", 3, 0x77);
		f.Hold(8, "zone-a", 3, 0x88);
		FenceOn on(&f);
		Fake db;
		db.affected[8] = 0; // 8's lease is no longer this session's
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OP_TradeAcceptClick", 7);
			db.QueryDatabase("DELETE FROM inventory WHERE character_id = 7 AND slot_id = 23");
			db.QueryDatabase("REPLACE INTO inventory (character_id, slot_id) VALUES (8, 23)");
			TEST_ASSERT(hs::db::Touch(8));
			o = u.Close();
		}
		TEST_ASSERT(!o.committed && o.failed && o.fence_failed);
		TEST_ASSERT(o.reason.find("fence: character 8 is no longer held by this session") == 0);
		TEST_ASSERT(!db.Has("COMMIT"));
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		TEST_ASSERT(f.committed.empty()); // 7's update ran, but nothing committed: no sequence is taken
		TEST_ASSERT_EQUALS(hs::db::Stats().fence_failed, (uint64) 1);
		TEST_ASSERT_EQUALS(hs::db::Stats().failed, (uint64) 1);
		TEST_ASSERT(!db.Unit().open);
	}

	// world-ha.md 16: in a tick with five autosaves where one character's lease was moved away, the other four commit.
	void FiveAutosavesTest()
	{
		Reset();
		TestFence f;
		for (uint32 c = 1; c <= 5; ++c) {
			f.Hold(c, "zone-a", 3, 100 + c);
		}
		FenceOn on(&f);
		Fake db;
		db.affected[3] = 0;
		db.rows.push_back({"SELECT `unit_seq`", {Row({"1", "1"})}});
		std::vector<hs::db::UnitOutcome> outs;
		{
			hs::db::UnitScope tick(db, "tick", 0, hs::db::UnitKind::CatchAll);
			for (uint32 c = 1; c <= 5; ++c) {
				hs::db::UnitScope save(db, "client tick", c);
				db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = " + std::to_string(c));
				hs::db::MarkFullSave(c);
				outs.push_back(save.Close());
			}
		}
		for (uint32 c = 1; c <= 5; ++c) {
			TEST_ASSERT_EQUALS(outs[c - 1].committed, c != 3);
			TEST_ASSERT_EQUALS(outs[c - 1].fence_failed, c == 3);
		}
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 4);
		TEST_ASSERT_EQUALS(db.Count("ROLLBACK"), (size_t) 1);
		TEST_ASSERT_EQUALS(f.committed.size(), (size_t) 4);
		for (const auto& q : f.committed) {
			TEST_ASSERT(q.character_id != 3);
		}
		// each unit's fence ran in its own transaction, right before its own end
		size_t rollback_at = 0;
		for (size_t i = 0; i < db.sent.size(); ++i) {
			if (db.sent[i] == "ROLLBACK") {
				rollback_at = i;
			}
		}
		TEST_ASSERT(db.sent[rollback_at - 1].find("`character_id` = 3 ") != std::string::npos);
		TEST_ASSERT_EQUALS(hs::db::Stats().committed, (uint64) 4);
		TEST_ASSERT_EQUALS(hs::db::Stats().fence_failed, (uint64) 1);
	}

	void FullSaveTest()
	{
		TestFence f;
		f.Hold(7, "zone-a", 3, 0x77);
		f.Hold(8, "zone-a", 3, 0x88);
		FenceOn on(&f);
		Fake db;
		{
			hs::db::UnitScope u(db, "client tick", 7);
			db.QueryDatabase("UPDATE character_data SET x = 1");
			hs::db::MarkFullSave(7);
			hs::db::MarkFullSave(7); // twice in one unit: one bump
			TEST_ASSERT(hs::db::Touch(8));
		}
		TEST_ASSERT(db.Has(hs::db::FenceHeldSql("zone-a", 3, 7, 0x77, true)));
		TEST_ASSERT(db.Has(hs::db::FenceHeldSql("zone-a", 3, 8, 0x88, false))); // 8 did not run a full save
		TEST_ASSERT(db.Has("COMMIT"));

		// MarkFullSave makes the character a participant, and does nothing with only the catch-all open
		Fake db2;
		{
			hs::db::UnitScope u(db2, "world message", 0);
			db2.QueryDatabase("UPDATE character_data SET x = 1");
			hs::db::MarkFullSave(8);
			TEST_ASSERT_EQUALS(db2.Unit().participants.size(), (size_t) 1);
		}
		TEST_ASSERT(db2.Has(hs::db::FenceHeldSql("zone-a", 3, 8, 0x88, true)));
		Fake db3;
		{
			hs::db::UnitScope t(db3, "tick", 0, hs::db::UnitKind::CatchAll);
			db3.QueryDatabase("UPDATE spawn2 SET x = 1");
			hs::db::MarkFullSave(8);
			TEST_ASSERT(db3.Unit().full_saves.empty());
		}
		TEST_ASSERT_EQUALS(db3.CountPrefix("UPDATE `hs_character_online`"), (size_t) 0);
	}

	// A character this zone does not hold: no live held lease anywhere, or the unit rolls back.
	void OfflineTest()
	{
		TestFence f;
		FenceOn on(&f);
		const std::string sel = "SELECT c.`holder_id`";
		{ // no row: an offline character
			Fake db;
			{
				hs::db::UnitScope u(db, "world message", 0);
				db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = 9");
				TEST_ASSERT(hs::db::Touch(9));
			}
			TEST_ASSERT(db.Has(hs::db::FenceOfflineSql(9, 15)));
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		}
		{ // a live lease of another holder: refused
			Fake db;
			db.rows.push_back({sel, {Row({"zone-b", "4", "99", "1"})}});
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "world message", 0);
				db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = 9");
				TEST_ASSERT(hs::db::Touch(9));
				o = u.Close();
			}
			TEST_ASSERT(o.fence_failed);
			TEST_ASSERT(o.reason.find("held live by holder zone-b epoch 4") != std::string::npos);
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		}
		{ // a dead holder's lease: allowed
			Fake db;
			db.rows.push_back({sel, {Row({"zone-b", "4", "99", "0"})}});
			{
				hs::db::UnitScope u(db, "world message", 0);
				db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = 9");
				TEST_ASSERT(hs::db::Touch(9));
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		}
		{ // this zone's own lease, given up a moment ago (the release not run yet): allowed
			Fake db;
			db.rows.push_back({sel, {Row({"zone-a", "3", "99", "1"})}});
			f.released.insert(99);
			{
				hs::db::UnitScope u(db, "world message", 0);
				db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = 9");
				TEST_ASSERT(hs::db::Touch(9));
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
			f.released.clear();
		}
	}

	void NoLeaseAndOffTest()
	{
		TestFence f;
		f.NoLease(7); // LeaseMode 0, or a gate that failed open
		FenceOn on(&f);
		{
			Fake db;
			{
				hs::db::UnitScope u(db, "OP_MoveItem", 7);
				db.QueryDatabase("UPDATE inventory SET slot_id = 2");
			}
			TEST_ASSERT_EQUALS(db.CountPrefix("UPDATE `hs_character_online`"), (size_t) 0);
			TEST_ASSERT_EQUALS(db.CountPrefix("SELECT"), (size_t) 0);
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		}
		{ // UnitMode 1: the fence is installed but off
			f.on = false;
			f.Hold(7, "zone-a", 3, 0x77);
			Fake db;
			db.affected[7] = 0;
			{
				hs::db::UnitScope u(db, "OP_MoveItem", 7);
				db.QueryDatabase("UPDATE inventory SET slot_id = 2");
			}
			TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 3);
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		}
		{ // no fence on the thread at all
			hs::db::SetFence(nullptr);
			Fake db;
			{
				hs::db::UnitScope u(db, "OP_MoveItem", 7);
				db.QueryDatabase("UPDATE inventory SET slot_id = 2");
			}
			TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 3);
		}
	}

	// A lock wait timeout on the lease row (a MoveLeases holds it) or a lost connection in the fence: rolled back.
	void ErrorTest()
	{
		TestFence f;
		f.Hold(7, "zone-a", 3, 0x77);
		FenceOn on(&f);
		{
			Fake db;
			db.fail.push_back({"UPDATE `hs_character_online`", 1205});
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "OP_MoveItem", 7);
				db.QueryDatabase("UPDATE inventory SET slot_id = 2");
				o = u.Close();
			}
			TEST_ASSERT(o.fence_failed && !o.committed);
			TEST_ASSERT(o.reason.find("error 1205") != std::string::npos);
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
		}
		{
			Fake db;
			db.fail.push_back({"SELECT c.`holder_id`", 2013});
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "world message", 0);
				db.QueryDatabase("UPDATE character_data SET x = 1");
				TEST_ASSERT(hs::db::Touch(9));
				o = u.Close();
			}
			TEST_ASSERT(o.fence_failed && !o.committed);
		}
	}

	void NotBegunTest()
	{
		TestFence f;
		f.Hold(7, "zone-a", 3, 0x77);
		FenceOn on(&f);
		Fake db;
		{
			hs::db::UnitScope u(db, "OP_Consider", 7);
			db.QueryDatabase("SELECT 1");
		}
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1); // nothing begun, nothing fenced
		{ // a failed unit rolls back without fencing
			Fake db2;
			db2.fail.push_back({"UPDATE inventory", 1213});
			{
				hs::db::UnitScope u(db2, "OP_MoveItem", 7);
				db2.QueryDatabase("UPDATE inventory SET slot_id = 2");
			}
			TEST_ASSERT_EQUALS(db2.CountPrefix("UPDATE `hs_character_online`"), (size_t) 0);
			TEST_ASSERT_EQUALS(db2.sent.back(), std::string("ROLLBACK"));
		}
		{ // the catch-all with no zone participant is not fenced
			Fake db3;
			{
				hs::db::UnitScope t(db3, "tick", 0, hs::db::UnitKind::CatchAll);
				db3.QueryDatabase("UPDATE spawn2 SET x = 1");
				TEST_ASSERT(hs::db::Touch(7)); // logged as a catch-all character write, not a participant
			}
			TEST_ASSERT_EQUALS(db3.sent.size(), (size_t) 3);
		}
	}

	// A corpse write: its zone is the participant, not its owner (usually loaded elsewhere). S5-13's zone check
	// decides; a failed one rolls back.
	void ZoneParticipantTest()
	{
		TestFence f;
		FenceOn on(&f);
		{
			Fake db;
			db.rows.push_back({"SELECT c.`holder_id`", {Row({"zone-b", "4", "99", "1"})}}); // the owner is live elsewhere
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "OP_CastSpell", 0); // a rez: the corpse's owner is in another zone
				db.QueryDatabase("UPDATE character_corpses SET is_rezzed = 1");
				TEST_ASSERT(hs::db::TouchCorpse(9, 22, 0));
				TEST_ASSERT(db.Unit().participants.empty());
				o = u.Close();
			}
			TEST_ASSERT(o.committed);
			TEST_ASSERT_EQUALS(db.CountPrefix("SELECT c.`holder_id`"), (size_t) 0);
			TEST_ASSERT_EQUALS(f.zones_checked.size(), (size_t) 1);
			TEST_ASSERT(f.zones_checked[0] == std::make_pair(22u, 0u));
		}
		{
			f.zone_ok = false;
			Fake db;
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope t(db, "tick", 0, hs::db::UnitKind::CatchAll);
				db.QueryDatabase("UPDATE character_corpses SET x = 1");
				hs::db::AddZoneParticipant(22, 0);
				hs::db::AddZoneParticipant(22, 0); // once
				TEST_ASSERT_EQUALS(db.Unit().zones.size(), (size_t) 1);
			}
			TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));
			f.zone_ok = true;
		}
	}

	// OutsideUnit ends a segment: it is fenced as its own commit, and the unit's next segment again.
	void OutsideUnitSegmentsTest()
	{
		TestFence f;
		f.Hold(7, "zone-a", 3, 0x77);
		FenceOn on(&f);
		Fake db;
		{
			hs::db::UnitScope u(db, "OP_MoveItem", 7);
			db.QueryDatabase("UPDATE inventory SET slot_id = 2");
			hs::db::MarkFullSave(7);
			{
				hs::db::OutsideUnit out; // commits the first segment, fenced (with the save)
				db.QueryDatabase("CREATE TABLE IF NOT EXISTS addon_x (a INT)");
			}
			db.QueryDatabase("UPDATE inventory SET slot_id = 3");
		}
		TEST_ASSERT(db.Has(hs::db::FenceHeldSql("zone-a", 3, 7, 0x77, true)));
		TEST_ASSERT(db.Has(hs::db::FenceHeldSql("zone-a", 3, 7, 0x77, false)));
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 2);
	}
	// The zone's lease book: held, loaded without a lease and not here; a wrong token's drop is a no-op; the sequences
	// only for the held token; a token given up by this zone passes the offline check for 60 s, and only for this
	// holder and epoch; a ghost's retired token never does.
	void BookTest()
	{
		ScriptedBook b;
		TEST_ASSERT(b.Held(7).kind == hs::db::HeldLease::Kind::NotHere);
		b.loaded_without_lease.insert(5);
		TEST_ASSERT(b.Held(5).kind == hs::db::HeldLease::Kind::NoLease);
		b.Hold(0, 0x11);
		b.Hold(6, 0);
		TEST_ASSERT_EQUALS(b.HeldToken(0), (uint64) 0);
		TEST_ASSERT_EQUALS(b.HeldToken(6), (uint64) 0);

		b.Hold(7, 0x77);
		auto h = b.Held(7);
		TEST_ASSERT(h.kind == hs::db::HeldLease::Kind::Held);
		TEST_ASSERT_EQUALS(h.holder_id, std::string("zone-a"));
		TEST_ASSERT_EQUALS(h.holder_epoch, (uint64) 3);
		TEST_ASSERT_EQUALS(h.lease_token, (uint64) 0x77);
		b.holder = {"", 0}; // no holder: not fenced
		TEST_ASSERT(b.Held(7).kind == hs::db::HeldLease::Kind::NoLease);
		b.holder = {"zone-a", 3};

		TEST_ASSERT(!b.Get(7).known);
		b.Committed(7, 0x99, 5, 5); // another token's sequences: ignored
		TEST_ASSERT(!b.Get(7).known);
		b.Committed(7, 0x77, 12, 4);
		TEST_ASSERT(b.Get(7).known);
		TEST_ASSERT_EQUALS(b.Get(7).unit_seq, (uint64) 12);
		TEST_ASSERT_EQUALS(b.Get(7).save_seq, (uint64) 4);

		b.Drop(7, 0x99, true); // an old session's late drop: the held lease stays
		TEST_ASSERT_EQUALS(b.HeldToken(7), (uint64) 0x77);
		TEST_ASSERT(!b.OwnReleased(7, "zone-a", 3, 0x99));

		b.Drop(7, 0x77, true); // a logout
		TEST_ASSERT_EQUALS(b.HeldToken(7), (uint64) 0);
		TEST_ASSERT(!b.Get(7).known);
		TEST_ASSERT(b.Held(7).kind == hs::db::HeldLease::Kind::NotHere);
		TEST_ASSERT(b.OwnReleased(7, "zone-a", 3, 0x77));
		TEST_ASSERT(!b.OwnReleased(7, "zone-b", 3, 0x77)); // another holder
		TEST_ASSERT(!b.OwnReleased(7, "zone-a", 4, 0x77)); // another epoch of this holder
		TEST_ASSERT(!b.OwnReleased(7, "zone-a", 3, 0x78)); // another token
		TEST_ASSERT(!b.OwnReleased(8, "zone-a", 3, 0x77)); // another character
		b.now += hs::db::FenceBook::kReleasedKeepMs - 1;
		TEST_ASSERT(b.OwnReleased(7, "zone-a", 3, 0x77));
		b.now += 1;
		TEST_ASSERT(!b.OwnReleased(7, "zone-a", 3, 0x77)); // 60 s on: the lease worker had its time

		// a held lease again: a new session's sequences start unknown
		b.Hold(7, 0x7a);
		b.Committed(7, 0x7a, 1, 1);
		b.Hold(7, 0x7b);
		TEST_ASSERT(!b.Get(7).known);

		// a ghost's retire: the new session takes the lease over, so the old token is not this zone's release
		b.Hold(8, 0x88);
		b.Drop(8, 0x88, false);
		TEST_ASSERT_EQUALS(b.HeldToken(8), (uint64) 0);
		TEST_ASSERT(!b.OwnReleased(8, "zone-a", 3, 0x88));
	}

	// The ghost hand-over (world-ha.md 5.4, 6.10), as Handle_Connect_OP_ZoneEntry runs it: the old session's save is a
	// unit of its own inside the zone-entry packet's unit, fenced and committed on the old token before RetireLease
	// drops it; the new session's units are fenced on the new token. Done the other way round (the drop first), the
	// ghost save is refused: the character is then not held here, and its live lease (the old token, not a release of
	// this zone's) fails the offline check.
	void GhostHandOverTest()
	{
		const std::string sel = "SELECT c.`holder_id`";
		{
			ScriptedBook b;
			b.Hold(7, 0x70);
			FenceOn on(&b);
			Fake db;
			{
				hs::db::UnitScope entry(db, "OP_ZoneEntry", 0);
				{
					hs::db::OutsideUnit outside;
					hs::db::UnitScope ghost(db, "ghost save", 7);
					db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = 7");
					const auto o = ghost.Close();
					TEST_ASSERT(o.committed && !o.fence_failed);
				}
				b.Drop(7, 0x70, false); // RetireLease
				// the new session is still waiting for its lease: not loaded here, and its acquire replaces the old row
			}
			const auto held_old = hs::db::FenceHeldSql("zone-a", 3, 7, 0x70, false);
			size_t     i_fence = db.sent.size(), i_commit = db.sent.size();
			for (size_t i = 0; i < db.sent.size(); ++i) {
				if (db.sent[i] == held_old && i_fence == db.sent.size()) {
					i_fence = i;
				}
				if (db.sent[i] == "COMMIT" && i_commit == db.sent.size()) {
					i_commit = i;
				}
			}
			TEST_ASSERT(i_fence < i_commit && i_commit < db.sent.size()); // fenced on the old token, then committed

			b.Hold(7, 0x71); // the new session's lease is confirmed
			Fake db2;
			{
				hs::db::UnitScope u(db2, "OP_MoveItem", 7);
				db2.QueryDatabase("UPDATE inventory SET slot_id = 2 WHERE character_id = 7");
			}
			TEST_ASSERT(db2.Has(hs::db::FenceHeldSql("zone-a", 3, 7, 0x71, false)));
			TEST_ASSERT_EQUALS(db2.sent.back(), std::string("COMMIT"));
		}
		{ // the wrong order: retired first, then the ghost's save
			ScriptedBook b;
			b.Hold(7, 0x70);
			b.Drop(7, 0x70, false);
			FenceOn on(&b);
			Fake db;
			db.rows.push_back({sel, {Row({"zone-a", "3", "112", "1"})}}); // 0x70: the old token's live row
			hs::db::UnitOutcome o;
			{
				hs::db::OutsideUnit outside;
				hs::db::UnitScope ghost(db, "ghost save", 7);
				db.QueryDatabase("UPDATE character_data SET x = 1 WHERE id = 7");
				o = ghost.Close();
			}
			TEST_ASSERT(o.fence_failed && !o.committed);
			TEST_ASSERT(o.reason.find("is not loaded here and is held live by holder zone-a epoch 3") != std::string::npos);
		}
	}
};

class DbUnitFenceLiveTest : public Test::Suite {
public:
	static bool Enabled()
	{
		const char* v      = std::getenv("HS_TEST_DB");
		const char* schema = std::getenv("HS_TEST_DB_SCHEMA");
		if (!v || std::string(v) != "1" || !schema || !*schema || !Config) {
			std::printf("DbUnitFenceLiveTest: skipped (set HS_TEST_DB=1 and HS_TEST_DB_SCHEMA to a test schema; "
			            "utils/cluster/smoke/w5_5c_db_fence.sh does both)\n");
			return false;
		}
		return true;
	}

	DbUnitFenceLiveTest() { TEST_ADD(DbUnitFenceLiveTest::LiveTest); }

private:
	struct Conn : DBcore {
		bool Connect()
		{
			return Open(Config->DatabaseHost.c_str(), Config->DatabaseUsername.c_str(),
			            Config->DatabasePassword.c_str(), std::getenv("HS_TEST_DB_SCHEMA"), Config->DatabasePort);
		}
		std::string One(const std::string& sql)
		{
			auto r = QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return "<failed>";
			}
			auto row = r.begin();
			return row[0] ? row[0] : "<null>";
		}
	};

	// One unit for `cid` writing row `id` of the scratch table.
	static hs::db::UnitOutcome Write(Conn& a, const std::string& t, uint32 cid, int id, bool full_save = false)
	{
		hs::db::UnitScope u(a, "live", cid);
		a.QueryDatabase("INSERT INTO " + t + " VALUES (" + std::to_string(id) + ", " + std::to_string(cid) + ")");
		if (full_save) {
			hs::db::MarkFullSave(cid);
		}
		return u.Close();
	}

	void LiveTest()
	{
		Conn a;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		// the test schema is empty and its own: the two lease tables are made here, as the migrations make them
		TEST_ASSERT(a.QueryDatabase(hs::lease::kCreateSql).Success());
		TEST_ASSERT(a.QueryDatabase(
			"CREATE TABLE IF NOT EXISTS `hs_holders` (`holder_id` varchar(64) NOT NULL, `kind` tinyint unsigned NOT NULL, "
			"`epoch` bigint unsigned NOT NULL, `heartbeat_at` datetime(3) NOT NULL, PRIMARY KEY (`holder_id`)) "
			"ENGINE=InnoDB").Success());
#ifndef _WIN32
		const std::string t = "hs_test_w5_5c_" + std::to_string(getpid());
#else
		const std::string t = "hs_test_w5_5c";
#endif
		a.QueryDatabase("DROP TABLE IF EXISTS " + t);
		TEST_ASSERT(a.QueryDatabase("CREATE TABLE " + t + " (id INT PRIMARY KEY, cid INT) ENGINE=InnoDB").Success());
		a.QueryDatabase("DELETE FROM hs_character_online");
		a.QueryDatabase("DELETE FROM hs_holders");
		TEST_ASSERT(a.QueryDatabase("INSERT INTO hs_holders VALUES ('test-a', 2, 5, NOW(3)), ('test-b', 2, 9, NOW(3))")
			.Success());
		auto lease = [&](uint32 cid, const char* holder, uint64 epoch, uint64 token) {
			return a.QueryDatabase(fmt::format(
				"INSERT INTO hs_character_online (character_id, account_id, state, holder_id, holder_epoch, lease_token, "
				"zone_id, instance_id, session_id, acquired_at, updated_at) VALUES ({}, {}, 1, '{}', {}, {}, 2, 0, 1, "
				"NOW(3), NOW(3))", cid, cid, holder, epoch, token)).Success();
		};
		TestFence f;
		FenceOn on(&f);
		for (uint32 c = 1; c <= 5; ++c) {
			TEST_ASSERT(lease(c, "test-a", 5, 1000 + c));
			f.Hold(c, "test-a", 5, 1000 + c);
		}

		// a held character commits, its unit_seq goes up; a full save bumps save_seq as well
		TEST_ASSERT(Write(a, t, 1, 1).committed);
		TEST_ASSERT(Write(a, t, 1, 2, true).committed);
		TEST_ASSERT_EQUALS(a.One("SELECT CONCAT(unit_seq, ',', save_seq) FROM hs_character_online WHERE character_id = 1"),
		                   std::string("2,1"));
		TEST_ASSERT(!f.committed.empty() && f.committed.back().unit_seq == 2 && f.committed.back().save_seq == 1);

		// five autosaves in one tick, character 3's lease moved to another holder (MoveLeases): four commit
		TEST_ASSERT(a.QueryDatabase("UPDATE hs_character_online SET holder_id = 'test-b', holder_epoch = 9 "
		                            "WHERE character_id = 3").Success());
		{
			hs::db::UnitScope tick(a, "tick", 0, hs::db::UnitKind::CatchAll);
			for (uint32 c = 1; c <= 5; ++c) {
				const auto o = Write(a, t, c, 10 + static_cast<int>(c), true);
				TEST_ASSERT_EQUALS(o.committed, c != 3);
			}
		}
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id BETWEEN 11 AND 15"), std::string("4"));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id = 13"), std::string("0"));
		TEST_ASSERT_EQUALS(a.One("SELECT unit_seq FROM hs_character_online WHERE character_id = 3"), std::string("0"));
		TEST_ASSERT_EQUALS(a.One("SELECT unit_seq FROM hs_character_online WHERE character_id = 4"), std::string("1"));

		// a second session took the lease (a new token): the old session's write is refused
		TEST_ASSERT(a.QueryDatabase("UPDATE hs_character_online SET lease_token = 7777 WHERE character_id = 4").Success());
		TEST_ASSERT(!Write(a, t, 4, 20).committed);
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id = 20"), std::string("0"));

		// not loaded here: no row commits; a live lease of another holder is refused; a dead one is not
		TEST_ASSERT(Write(a, t, 6, 30).committed);
		TEST_ASSERT(!Write(a, t, 3, 31).committed); // 3 is live on test-b (not held here any more)
		f.held.erase(3);
		TEST_ASSERT(!Write(a, t, 3, 32).committed);
		TEST_ASSERT(a.QueryDatabase("UPDATE hs_holders SET heartbeat_at = NOW(3) - INTERVAL 60 SECOND "
		                            "WHERE holder_id = 'test-b'").Success());
		TEST_ASSERT(Write(a, t, 3, 33).committed); // its holder is dead
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id IN (30, 31, 32, 33)"), std::string("2"));
		TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("0"));

		// Lose the old DB session while this zone still holds its in-memory lease.
		// A second session takes over before the old writer reconnects.
		Conn peer;
		TEST_ASSERT(peer.Connect());
		const auto old_id = a.One("SELECT CONNECTION_ID()");
		TEST_ASSERT(peer.QueryDatabase("KILL CONNECTION " + old_id).Success());
		TEST_ASSERT(peer.QueryDatabase(
			"UPDATE hs_character_online SET holder_id='test-b', holder_epoch=9, lease_token=9001 "
			"WHERE character_id=1 AND holder_id='test-a' AND holder_epoch=5 AND lease_token=1001").RowsAffected() == 1);
		TEST_ASSERT(a.Reconnect());
		TEST_ASSERT(a.One("SELECT CONNECTION_ID()") != old_id);
		const auto seq = "SELECT CONCAT(unit_seq, ',', save_seq) FROM hs_character_online WHERE character_id=1";
		const auto before = peer.One(seq);
		TEST_ASSERT_EQUALS(before, std::string("3,2"));
		const auto callbacks = f.committed.size();
		TEST_ASSERT(!Write(a, t, 1, 40, true).committed);
		TEST_ASSERT_EQUALS(f.committed.size(), callbacks);
		TEST_ASSERT_EQUALS(peer.One(seq), before);
		TEST_ASSERT_EQUALS(peer.One("SELECT COUNT(*) FROM " + t + " WHERE id=40"), std::string("0"));
		TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("0"));
		f.Hold(1, "test-b", 9, 9001);
		TEST_ASSERT(Write(a, t, 1, 41, true).committed);
		TEST_ASSERT_EQUALS(peer.One("SELECT COUNT(*) FROM " + t + " WHERE id=41"), std::string("1"));
		TEST_ASSERT_EQUALS(peer.One(seq), std::string("4,3"));

		TEST_ASSERT(a.QueryDatabase("DROP TABLE " + t).Success());
		a.QueryDatabase("DELETE FROM hs_character_online");
		a.QueryDatabase("DELETE FROM hs_holders");
	}
};
