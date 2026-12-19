#pragma once

// Slice W5-5d (docs/server/world-ha.md 6.5, 6.12, 16): poison and audit, Hailstorm:UnitMode 3.
//
// DbUnitPoisonTest runs DBcore (and SharedDatabase's inventory saves) against a scripted connection with a test fence
// standing in for the zone (zone/zone_fence.cpp). It checks: a trade unit whose INSERT loses the connection is rolled
// back and poisons both traders, and the fence's Poisoned hook gets the outcome with what the unit tried to move; after
// that SaveInventory, UpdateInventorySlot, DeleteInventorySlot (and every Touch: SaveCharacterCurrency's guard) for a
// poisoned character write nothing, anywhere; a unit opened for a poisoned client (its OnDisconnect) does not add it,
// and the partner's writes in the same unit commit; a unit whose begin failed poisons too; only characters loaded here
// are poisoned; below mode 3 nobody is; the catch-all never poisons, and in mode 3 a character write with only the
// catch-all open is refused and fails it; RefuseInUnit (a ghost's retired session) refuses one character's writes in
// one unit only; ClearPoison; the audit JSON; the zone connection's timeouts. And the wave 5 bug: a corpse saved by the
// tick in a "corpse save" unit of its own is no catch-all character write (UnitMode 2 no longer depends on the
// catch-all), its zone is fenced at its commit, and the tick's earlier writes commit on their own. Review fixes: a
// failed death unit hands the zone its corpse owner (StaleCorpses: the zone drops the corpse's memory and loads it
// again from its row, so its items are not in both the corpse and the inventory), and a two-party transfer with a
// poisoned side is refused (AnyPoisonedHere) before it moves anything.

#include "common/dbcore.h"
#include "common/hs_db_unit.h"
#include "common/item_data.h"
#include "common/item_instance.h"
#include "common/shareddb.h"
#include "cppunit/cpptest.h"


#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

class DbUnitPoisonTest : public Test::Suite {
public:
	DbUnitPoisonTest()
	{
		TEST_ADD(DbUnitPoisonTest::TradeFailurePoisonsBothTest);
		TEST_ADD(DbUnitPoisonTest::PoisonedWritesNothingTest);
		TEST_ADD(DbUnitPoisonTest::PartnerCommitsTest);
		TEST_ADD(DbUnitPoisonTest::BeginFailedTest);
		TEST_ADD(DbUnitPoisonTest::OnlyLoadedHereTest);
		TEST_ADD(DbUnitPoisonTest::ModeBelowThreeTest);
		TEST_ADD(DbUnitPoisonTest::CatchAllTest);
		TEST_ADD(DbUnitPoisonTest::RetiredRefusalTest);
		TEST_ADD(DbUnitPoisonTest::ClearTest);
		TEST_ADD(DbUnitPoisonTest::AuditJsonTest);
		TEST_ADD(DbUnitPoisonTest::CorpseOwnUnitTest);
		TEST_ADD(DbUnitPoisonTest::ZoneTimeoutsTest);
		TEST_ADD(DbUnitPoisonTest::FailedDeathStaleCorpseTest);
		TEST_ADD(DbUnitPoisonTest::PartnerPoisonedAcceptTest);
	}

private:
	// The zone's side, scripted: everyone in `loaded` is held here (or loaded without a lease); Poisoned records.
	struct PoisonFence : hs::db::Fence {
		bool                              fence_on  = true;
		bool                              poison_on = true;
		std::set<uint32>                  loaded;
		std::vector<hs::db::UnitOutcome>  poisoned_units;
		std::vector<std::pair<uint32, uint32>> zones_checked;

		bool On() override { return fence_on; }
		bool PoisonOn() override { return poison_on; }
		hs::db::HeldLease Held(uint32 cid) override
		{
			hs::db::HeldLease h;
			h.kind = loaded.count(cid) ? hs::db::HeldLease::Kind::NoLease : hs::db::HeldLease::Kind::NotHere;
			return h;
		}
		bool CheckZone(hs::db::FenceConnection&, uint32 zone_id, uint32 instance_id, std::string&) override
		{
			zones_checked.emplace_back(zone_id, instance_id);
			return true;
		}
		std::vector<hs::db::UnitOutcome>  stale_units;
		void Poisoned(const hs::db::UnitOutcome& o) override { poisoned_units.push_back(o); }
		void StaleCorpses(const hs::db::UnitOutcome& o) override { stale_units.push_back(o); }
	};

	struct FenceOn {
		explicit FenceOn(hs::db::Fence* f) { hs::db::SetFence(f); }
		~FenceOn() { hs::db::SetFence(nullptr); }
	};

	// SharedDatabase on a scripted connection: statements go to `sent`; one containing a key of `fail` gets its error.
	struct Fake : SharedDatabase {
		std::vector<std::string>                    sent;
		std::vector<std::pair<std::string, uint32>> fail;
		Fake()
		{
			SetStatementHookForTest([this](std::string_view q) -> uint32 {
				sent.emplace_back(q);
				for (const auto& [key, e] : fail) {
					if (q.find(key) != std::string_view::npos) {
						return e;
					}
				}
				return 0;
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
		size_t Containing(const std::string& s) const
		{
			size_t n = 0;
			for (const auto& q : sent) {
				n += q.find(s) != std::string::npos;
			}
			return n;
		}
	};

	static void Reset(std::initializer_list<uint32> ids)
	{
		for (auto id : ids) {
			hs::db::ClearPoison(id);
		}
		hs::db::Stats() = hs::db::UnitStats{};
	}

	static bool Has(const std::vector<uint32>& v, uint32 id) { return std::find(v.begin(), v.end(), id) != v.end(); }

	// A trade accept click: both sides' items and coin, the second INSERT loses the connection (the DB stopped
	// answering: the zone connection's read timeout). Both traders are poisoned; the fence hears it once, with the
	// unit's label and what it tried to move.
	void TradeFailurePoisonsBothTest()
	{
		Reset({26, 27});
		PoisonFence f;
		f.loaded = {26, 27};
		FenceOn on(&f);
		Fake db;
		db.fail.push_back({"`slot_id` = 24", 2013u});
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OP_TradeAcceptClick", 26);
			TEST_ASSERT(db.DeleteInventorySlot(26, 23)); // 26 gives its general1 item
			hs::db::CoinNote coin;
			coin.character_id = 26;
			coin.platinum     = 90;
			TEST_ASSERT(hs::db::Touch(26)); // SaveCharacterCurrency's guard, then its note
			hs::db::NoteCoin(coin);
			TEST_ASSERT(!db.DeleteInventorySlot(27, 24)); // 27's side: the connection is lost here
			o = u.Close();
		}
		TEST_ASSERT(o.failed);
		TEST_ASSERT(!o.committed);
		TEST_ASSERT(Has(o.poisoned, 26) && Has(o.poisoned, 27));
		TEST_ASSERT(hs::db::IsPoisoned(26) && hs::db::IsPoisoned(27));
		TEST_ASSERT_EQUALS(hs::db::PoisonedCount(), (size_t) 2);
		TEST_ASSERT_EQUALS(f.poisoned_units.size(), (size_t) 1);
		const auto& p = f.poisoned_units[0];
		TEST_ASSERT_EQUALS(p.label, std::string("OP_TradeAcceptClick"));
		TEST_ASSERT_EQUALS(p.poisoned.size(), (size_t) 2);
		TEST_ASSERT_EQUALS(p.items.size(), (size_t) 2);
		TEST_ASSERT(p.items[0].character_id == 26 && p.items[0].slot == 23 && p.items[0].item_id == 0);
		TEST_ASSERT(p.items[1].character_id == 27 && p.items[1].slot == 24);
		TEST_ASSERT_EQUALS(p.coins.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(p.coins[0].platinum, (uint32) 90);
		TEST_ASSERT_EQUALS(hs::db::Stats().poisoned, (uint64) 2);
		Reset({26, 27});
	}

	// world-ha.md 16, db_unit_poison_test: after poison, SaveInventory and SaveCharacterCurrency for that character
	// write nothing (in a unit, in the catch-all, with no unit at all).
	void PoisonedWritesNothingTest()
	{
		Reset({26});
		hs::db::Poison(26);
		PoisonFence f;
		f.loaded = {26};
		FenceOn on(&f);
		Fake db;
		EQ::ItemData data{};
		data.ID       = 1001;
		data.MaxCharges = 0;
		EQ::ItemInstance inst(&data, 1);
		{
			hs::db::UnitScope u(db, "client tick", 26);
			TEST_ASSERT(!db.SaveInventory(26, &inst, 23));
			TEST_ASSERT(!db.UpdateInventorySlot(26, &inst, 23));
			TEST_ASSERT(!db.DeleteInventorySlot(26, 23));
			TEST_ASSERT(!db.SaveInventory(26, nullptr, 23));
			TEST_ASSERT(!hs::db::Touch(26)); // SaveCharacterCurrency, SaveCharacterData, SavePetInfo: nothing
			TEST_ASSERT(!hs::db::TouchCorpse(26, 2, 0));
			TEST_ASSERT(db.Unit().participants.empty());
		}
		{
			hs::db::UnitScope t(db, "tick", 0, hs::db::UnitKind::CatchAll);
			TEST_ASSERT(!db.SaveInventory(26, nullptr, 23));
		}
		TEST_ASSERT(!db.SaveInventory(26, nullptr, 23)); // no unit at all
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 0);
		TEST_ASSERT(hs::db::Stats().refused_writes >= 8);
		Reset({26});
	}

	// world-ha.md 6.5: a unit opened for a poisoned client (its OnDisconnect) does not add it; the partner's writes in
	// that unit go through and commit (its FinishTrade returns its items); the poisoned side is refused at Touch.
	void PartnerCommitsTest()
	{
		Reset({26, 27});
		hs::db::Poison(26);
		PoisonFence f;
		f.loaded = {26, 27};
		FenceOn on(&f);
		Fake db;
		EQ::ItemData data{};
		data.ID = 2002;
		EQ::ItemInstance inst(&data, 1);
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OnDisconnect", 26);
			TEST_ASSERT(db.Unit().participants.empty());
			TEST_ASSERT(Has(db.Unit().refused, 26));
			db.UpdateInventorySlot(27, &inst, 23); // the partner's item back (sent below; the fake reports no rows changed)
			TEST_ASSERT(!db.UpdateInventorySlot(26, &inst, 24)); // the poisoned side: nothing
			hs::db::MarkFullSave(26);                             // never a participant, never fenced
			o = u.Close();
		}
		TEST_ASSERT(o.committed);
		TEST_ASSERT_EQUALS(o.participants.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(o.participants[0], (uint32) 27);
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Containing("`character_id` = 26"), (size_t) 0);
		TEST_ASSERT(db.Containing("2002") >= 1);
		TEST_ASSERT(!hs::db::IsPoisoned(27));
		TEST_ASSERT(f.poisoned_units.empty());
		Reset({26, 27});
	}

	// The DB was gone before the unit's first write: START TRANSACTION fails, every write is refused. Nothing was
	// written, but memory moved on: the participants are poisoned too.
	void BeginFailedTest()
	{
		Reset({30});
		PoisonFence f;
		f.loaded = {30};
		FenceOn on(&f);
		Fake db;
		db.fail.push_back({"START TRANSACTION", 2006u});
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OP_ShopPlayerBuy", 30);
			TEST_ASSERT(!db.DeleteInventorySlot(30, 25));
			o = u.Close();
		}
		TEST_ASSERT(o.failed && !o.begun && o.attempted);
		TEST_ASSERT(hs::db::IsPoisoned(30));
		TEST_ASSERT_EQUALS(f.poisoned_units.size(), (size_t) 1);

		// a failed unit that never tried to write (an add-on stopped by its budget before any write) poisons nobody
		Reset({31});
		{
			hs::db::UnitScope u(db, "player event", 31);
			hs::db::FailCurrentUnit("add-on budget");
			o = u.Close();
		}
		TEST_ASSERT(!hs::db::IsPoisoned(31));
		Reset({30, 31});
	}

	// Only characters loaded here are poisoned: a parcel's receiver or mail's (not loaded here) has no memory here.
	void OnlyLoadedHereTest()
	{
		Reset({26, 40});
		PoisonFence f;
		f.loaded = {26};
		FenceOn on(&f);
		Fake db;
		db.fail.push_back({"`character_id` = 40", 1205u});
		{
			hs::db::UnitScope u(db, "OP_ShopSendParcel", 26);
			TEST_ASSERT(db.DeleteInventorySlot(26, 23));
			TEST_ASSERT(!db.DeleteInventorySlot(40, 23)); // the fence would check 40 as offline; the lock wait failed
		}
		TEST_ASSERT(hs::db::IsPoisoned(26));
		TEST_ASSERT(!hs::db::IsPoisoned(40));
		TEST_ASSERT_EQUALS(f.poisoned_units.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(f.poisoned_units[0].poisoned.size(), (size_t) 1);
		Reset({26, 40});
	}

	// UnitMode 2 (and 1): a failed unit is rolled back and logged, nobody is poisoned (world-ha.md 6.10).
	void ModeBelowThreeTest()
	{
		Reset({26});
		PoisonFence f;
		f.loaded    = {26};
		f.poison_on = false;
		FenceOn on(&f);
		Fake db;
		db.fail.push_back({"`slot_id` = 23", 1213u});
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OP_LootItem", 26);
			TEST_ASSERT(!db.DeleteInventorySlot(26, 23));
			o = u.Close();
		}
		TEST_ASSERT(o.failed);
		TEST_ASSERT(o.poisoned.empty());
		TEST_ASSERT(!hs::db::IsPoisoned(26));
		TEST_ASSERT(f.poisoned_units.empty());
		// and no fence at all (a thread with none) poisons nobody either
		hs::db::SetFence(nullptr);
		{
			hs::db::UnitScope u(db, "OP_LootItem", 26);
			TEST_ASSERT(!db.DeleteInventorySlot(26, 23));
		}
		TEST_ASSERT(!hs::db::IsPoisoned(26));
		Reset({26});
	}

	// The catch-all never poisons anyone. In mode 3 a character write with only the catch-all open is refused and
	// fails it (world-ha.md 6.2); below mode 3 it is logged and goes through.
	void CatchAllTest()
	{
		Reset({26});
		PoisonFence f;
		f.loaded = {26};
		FenceOn on(&f);
		{
			Fake db;
			{
				hs::db::UnitScope t(db, "tick", 0, hs::db::UnitKind::CatchAll);
				db.QueryDatabase("UPDATE spawn2 SET enabled = 1");
				TEST_ASSERT(!db.DeleteInventorySlot(26, 23));
				TEST_ASSERT(db.Unit().failed);
			}
			TEST_ASSERT_EQUALS(db.Count("ROLLBACK"), (size_t) 1);
			TEST_ASSERT_EQUALS(db.Containing("`character_id` = 26"), (size_t) 0);
			TEST_ASSERT(!hs::db::IsPoisoned(26));
			TEST_ASSERT(f.poisoned_units.empty());
			TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_touches, (uint64) 1);
		}
		{
			f.poison_on = false;
			Fake db;
			{
				hs::db::UnitScope t(db, "tick", 0, hs::db::UnitKind::CatchAll);
				TEST_ASSERT(db.DeleteInventorySlot(26, 23));
			}
			TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
		}
		{
			// a catch-all that fails by itself (a lost connection) poisons nobody, in mode 3 too
			f.poison_on = true;
			Fake db;
			db.fail.push_back({"UPDATE spawn2", 2013u});
			{
				hs::db::UnitScope t(db, "tick", 0, hs::db::UnitKind::CatchAll);
				db.QueryDatabase("UPDATE spawn2 SET enabled = 1");
			}
			TEST_ASSERT(f.poisoned_units.empty());
		}
		Reset({26});
	}

	// A ghost's retired session (world-ha.md 5.4, 6.10): its units refuse its character's writes, the new session's
	// units do not. RefuseInUnit drops it from the participants too, so it is never fenced or poisoned.
	void RetiredRefusalTest()
	{
		Reset({26});
		PoisonFence f;
		f.loaded = {26};
		FenceOn on(&f);
		Fake db;
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "~Client", 26);
			hs::db::RefuseInUnit(26);
			TEST_ASSERT(db.Unit().participants.empty());
			TEST_ASSERT(!db.DeleteInventorySlot(26, 23));
			TEST_ASSERT(!hs::db::Touch(26));
			hs::db::MarkFullSave(26);
			TEST_ASSERT(db.Unit().full_saves.empty());
			o = u.Close();
		}
		TEST_ASSERT(o.participants.empty());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 0);
		{
			hs::db::UnitScope u(db, "OP_ClientUpdate", 26); // the new session
			TEST_ASSERT(db.DeleteInventorySlot(26, 23));
			o = u.Close();
		}
		TEST_ASSERT(o.committed);
		TEST_ASSERT(!hs::db::IsPoisoned(26));
		hs::db::RefuseInUnit(26); // no unit open: nothing
		Reset({26});
	}

	void ClearTest()
	{
		Reset({50, 51});
		TEST_ASSERT_EQUALS(hs::db::PoisonedCount(), (size_t) 0);
		TEST_ASSERT(!hs::db::PoisonedHere(50));
		hs::db::Poison(50);
		hs::db::Poison(50);
		hs::db::Poison(51);
		hs::db::Poison(0); // never
		TEST_ASSERT_EQUALS(hs::db::PoisonedCount(), (size_t) 2);
		TEST_ASSERT(hs::db::PoisonedHere(50));
		TEST_ASSERT(!hs::db::PoisonedHere(0));
		hs::db::ClearPoison(50);
		TEST_ASSERT(!hs::db::IsPoisoned(50));
		TEST_ASSERT(hs::db::IsPoisoned(51));
		TEST_ASSERT(!hs::db::Touch(51));
		TEST_ASSERT(hs::db::Touch(50));
		hs::db::ClearPoison(51);
		TEST_ASSERT_EQUALS(hs::db::PoisonedCount(), (size_t) 0);
		TEST_ASSERT(hs::db::Touch(51));
	}

	void AuditJsonTest()
	{
		hs::db::UnitOutcome o;
		o.label    = "OP_Trade\"Accept";
		o.reason   = "error 2013";
		o.poisoned = {26, 27};
		o.items    = {{26, 23, 0, 0}, {27, 23, 1001, 1}};
		hs::db::CoinNote c;
		c.character_id = 27;
		c.platinum     = 5;
		c.copper_cursor = 3;
		o.coins = {c};
		const auto j = hs::db::PoisonAuditJson(o);
		TEST_ASSERT_EQUALS(j, std::string(
			"{\"unit\":\"OP_Trade\\\"Accept\",\"reason\":\"error 2013\",\"characters\":[26,27],\"items\":["
			"{\"character\":26,\"slot\":23,\"item\":0,\"charges\":0},{\"character\":27,\"slot\":23,\"item\":1001,"
			"\"charges\":1}],\"coin\":[{\"character\":27,\"platinum\":5,\"gold\":0,\"silver\":0,\"copper\":0,"
			"\"platinum_bank\":0,\"gold_bank\":0,\"silver_bank\":0,\"copper_bank\":0,\"platinum_cursor\":0,"
			"\"gold_cursor\":0,\"silver_cursor\":0,\"copper_cursor\":3}],\"notes_dropped\":0}"));

		// notes: a slot's last content counts; past kMaxNotes they are counted, not kept; none outside an action unit
		Fake db;
		hs::db::NoteItem(26, 23, 1, 1); // no unit: nothing
		{
			hs::db::UnitScope u(db, "OP_MoveItem", 26);
			hs::db::NoteItem(26, 23, 1001, 1);
			hs::db::NoteItem(26, 23, 0, 0);
			TEST_ASSERT_EQUALS(db.Unit().items.size(), (size_t) 1);
			TEST_ASSERT_EQUALS(db.Unit().items[0].item_id, (uint32) 0);
			for (int i = 0; i < 200; ++i) {
				hs::db::NoteItem(26, 1000 + i, 5, 1);
			}
			TEST_ASSERT_EQUALS(db.Unit().items.size(), hs::db::kMaxNotes);
			TEST_ASSERT_EQUALS(db.Unit().notes_dropped, (uint32) (200 - (hs::db::kMaxNotes - 1)));
		}
		{
			hs::db::UnitScope t(db, "tick", 0, hs::db::UnitKind::CatchAll);
			hs::db::NoteItem(26, 23, 1, 1);
			TEST_ASSERT(db.Unit().items.empty());
		}
	}

	// The bug wave 5 found (W5-5b/W5-5c live runs, character 26): Corpse::Save from the tick wrote
	// UpdateCharacterCorpse with only the catch-all open. Corpse::Save now opens a "corpse save" unit of its own
	// (HS_UNIT(corpse_unit, "corpse save", 0), zone/corpse.cpp): this is that pattern.
	void CorpseOwnUnitTest()
	{
		Reset({26});
		PoisonFence f;
		f.loaded = {};
		f.poison_on = false; // UnitMode 2
		FenceOn on(&f);
		{
			Fake db;
			hs::db::UnitOutcome corpse;
			{
				hs::db::UnitScope tick(db, "tick", 0, hs::db::UnitKind::CatchAll);
				db.QueryDatabase("UPDATE spawn2 SET enabled = 1"); // the tick's own write before the corpse
				{
					hs::db::UnitScope u(db, "corpse save", 0); // Corpse::Save
					TEST_ASSERT(u.Owner());
					TEST_ASSERT(hs::db::TouchCorpse(26, 22, 0)); // UpdateCharacterCorpse
					db.QueryDatabase("UPDATE character_corpses SET rez_time = 5 WHERE id = 9");
					corpse = u.Close();
				}
				TEST_ASSERT(db.Unit().kind == hs::db::UnitKind::CatchAll); // the catch-all resumes
			}
			TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_touches, (uint64) 0);
			TEST_ASSERT(corpse.committed);
			TEST_ASSERT(corpse.participants.empty()); // the owner (loaded elsewhere) is not fenced
			TEST_ASSERT_EQUALS(f.zones_checked.size(), (size_t) 1);
			TEST_ASSERT(f.zones_checked[0] == std::make_pair(22u, 0u));
			// the tick's write committed before the corpse unit began, the corpse's on its own
			TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 2);
			TEST_ASSERT_EQUALS(db.sent[0], std::string("START TRANSACTION"));
			TEST_ASSERT_EQUALS(db.sent[2], std::string("COMMIT"));
			TEST_ASSERT_EQUALS(db.sent[3], std::string("START TRANSACTION"));
		}
		{
			// without its own unit (before the fix) it was a catch-all character write: counted and logged
			Fake db;
			hs::db::Stats() = hs::db::UnitStats{};
			{
				hs::db::UnitScope tick(db, "tick", 0, hs::db::UnitKind::CatchAll);
				TEST_ASSERT(hs::db::TouchCorpse(26, 22, 0));
			}
			TEST_ASSERT_EQUALS(hs::db::Stats().catch_all_touches, (uint64) 1);
		}
		{
			// inside an action (a loot click, a rez) the corpse save joins it
			Fake db;
			hs::db::UnitScope loot(db, "OP_LootItem", 27);
			hs::db::UnitScope u(db, "corpse save", 0);
			TEST_ASSERT(!u.Owner());
		}
		Reset({26});
	}

	// The zone connection's timeouts (W5-5d, world-ha.md 6.12, 13): a DB that stops answering fails the statement.
	void ZoneTimeoutsTest()
	{
		const auto o = DBcoreOptions::ZoneUnits();
		TEST_ASSERT_EQUALS(o.read_timeout_s, (uint32) 10);
		TEST_ASSERT_EQUALS(o.write_timeout_s, (uint32) 10);
		TEST_ASSERT_EQUALS(o.connect_timeout_s, (uint32) 5);
		TEST_ASSERT_EQUALS(o.init_command, std::string("SET SESSION innodb_lock_wait_timeout = 2"));
		TEST_ASSERT_EQUALS(std::string(hs::db::kPoisonKickMessage),
			std::string("Your last action could not be saved. Please log in again."));
	}

	// Review fix (W5-5d): a death unit that fails after the corpse's INSERT. The rollback leaves the items in the
	// inventory rows while the zone's new Corpse holds them too; once the owner's poison clears (its session ends),
	// that corpse's next save or a loot would make every item twice. The fence hears the corpse's owner
	// (StaleCorpses), and the zone drops the corpse's memory (Corpse::MarkStale, ProcessStale). While poisoned, the
	// corpse's writes are refused anyway. A failed "corpse save" unit of the tick (nobody poisoned) is handed over too;
	// a committed one, and any failure below mode 3, are not.
	void FailedDeathStaleCorpseTest()
	{
		Reset({26});
		PoisonFence f;
		f.loaded = {26};
		FenceOn on(&f);
		{
			Fake db;
			db.fail.push_back({"`slot_id` = 23", 2013u}); // the DB stops answering after the corpse's INSERT
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "death", 26);
				TEST_ASSERT(hs::db::TouchCorpse(26, 22, 0)); // SaveCharacterCorpse
				db.QueryDatabase("INSERT INTO character_corpses (charid) VALUES (26)");
				TEST_ASSERT(!db.DeleteInventorySlot(26, 23)); // the corpse takes the item: lost here
				o = u.Close();
			}
			TEST_ASSERT(o.failed && !o.committed);
			TEST_ASSERT(Has(o.poisoned, 26));
			TEST_ASSERT(Has(o.corpse_owners, 26));
			TEST_ASSERT_EQUALS(f.poisoned_units.size(), (size_t) 1);
			TEST_ASSERT_EQUALS(f.stale_units.size(), (size_t) 1);
			TEST_ASSERT(Has(f.stale_units[0].corpse_owners, 26));
			TEST_ASSERT(Has(f.stale_units[0].poisoned, 26));
			TEST_ASSERT_EQUALS(f.stale_units[0].label, std::string("death"));
			// the corpse's next save while poisoned: refused (the zone also drops the corpse; Corpse::Save is a no-op)
			TEST_ASSERT(!hs::db::TouchCorpse(26, 22, 0));
		}
		Reset({26});
		f.stale_units.clear();
		f.poisoned_units.clear();
		{
			// the tick's own corpse save fails: nobody to poison, but the corpse is stale all the same
			Fake db;
			db.fail.push_back({"character_corpses", 2013u});
			{
				hs::db::UnitScope u(db, "corpse save", 0);
				TEST_ASSERT(hs::db::TouchCorpse(26, 22, 0));
				db.QueryDatabase("UPDATE character_corpses SET rez_time = 5 WHERE id = 9");
			}
			TEST_ASSERT(f.poisoned_units.empty());
			TEST_ASSERT_EQUALS(f.stale_units.size(), (size_t) 1);
			TEST_ASSERT(f.stale_units[0].poisoned.empty());
			TEST_ASSERT(Has(f.stale_units[0].corpse_owners, 26));
			TEST_ASSERT(!hs::db::IsPoisoned(26));
		}
		f.stale_units.clear();
		{
			// committed: nothing is stale
			Fake db;
			{
				hs::db::UnitScope u(db, "corpse save", 0);
				TEST_ASSERT(hs::db::TouchCorpse(26, 22, 0));
				db.QueryDatabase("UPDATE character_corpses SET rez_time = 5 WHERE id = 9");
			}
			TEST_ASSERT(f.stale_units.empty());
		}
		{
			// below mode 3: no poison, no stale corpses (the behaviour of modes 1 and 2 is unchanged)
			f.poison_on = false;
			Fake db;
			db.fail.push_back({"character_corpses", 2013u});
			{
				hs::db::UnitScope u(db, "death", 26);
				TEST_ASSERT(hs::db::TouchCorpse(26, 22, 0));
				db.QueryDatabase("INSERT INTO character_corpses (charid) VALUES (26)");
			}
			TEST_ASSERT(f.stale_units.empty());
			TEST_ASSERT(!hs::db::IsPoisoned(26));
			f.poison_on = true;
		}
		Reset({26});
	}

	// Review fix (W5-5d): A (26) is poisoned (its tick unit failed; it is kicked only at its next tick), then B (27)
	// clicks accept. In B's unit A's writes are refused while B's commit: a completed FinishTrade would give B A's
	// items with A's rows untouched. The handler checks both sides first (AnyPoisonedHere) and cancels instead.
	void PartnerPoisonedAcceptTest()
	{
		Reset({26, 27});
		TEST_ASSERT(!hs::db::AnyPoisonedHere({27, 26})); // nobody poisoned: the fast path
		hs::db::Poison(26);
		TEST_ASSERT(hs::db::AnyPoisonedHere({27, 26}));
		TEST_ASSERT(hs::db::AnyPoisonedHere({26}));
		TEST_ASSERT(!hs::db::AnyPoisonedHere({27}));
		TEST_ASSERT(!hs::db::AnyPoisonedHere({0}));
		PoisonFence f;
		f.loaded = {26, 27};
		FenceOn on(&f);
		EQ::ItemData data{};
		data.ID = 3003;
		EQ::ItemInstance inst(&data, 1);
		{
			// what the guard prevents: the half of a completed trade that commits
			Fake db;
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "OP_TradeAcceptClick", 27);
				db.UpdateInventorySlot(27, &inst, 23);           // A's item to B: sent
				TEST_ASSERT(!db.DeleteInventorySlot(26, 3000));             // A's trade slot: refused
				o = u.Close();
			}
			TEST_ASSERT(o.committed); // one side moved, the other did not: why the handler must not get here
			TEST_ASSERT(db.Containing("3003") >= 1);
			TEST_ASSERT_EQUALS(db.Containing("`character_id` = 26"), (size_t) 0);
		}
		{
			// with the guard: cancelled, B's own trade item goes back to B, nothing for A, and the unit commits
			Fake db;
			hs::db::UnitOutcome o;
			{
				hs::db::UnitScope u(db, "OP_TradeAcceptClick", 27);
				if (hs::db::AnyPoisonedHere({27, 26})) {
					db.UpdateInventorySlot(27, &inst, 23); // FinishTrade(this): B's item back from its trade slot
					db.DeleteInventorySlot(27, 3000);
					TEST_ASSERT(!db.UpdateInventorySlot(26, &inst, 24)); // FinishTrade(other) for A: refused
				}
				o = u.Close();
			}
			TEST_ASSERT(o.committed);
			TEST_ASSERT_EQUALS(db.Containing("`character_id` = 26"), (size_t) 0);
			TEST_ASSERT(!hs::db::IsPoisoned(27));
			TEST_ASSERT(f.poisoned_units.empty());
		}
		Reset({26, 27});
	}
};
