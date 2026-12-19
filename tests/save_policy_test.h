#pragma once

// Slice W5-6 (docs/server/world-ha.md 7): the save policy.
//
// SavePolicyTest checks the batch of common/hs_save_policy.h against DBcore on a scripted connection: MarkSaveNow's
// requests in one action run one full save per character at its end, before the unit's COMMIT (the dirty flag runs one
// save per unit), however many rewards asked and from however many nested quest events; a save that already ran
// covers the requests before it (not those after); with units off the batch still saves once per action; two actions
// each save in their own transaction; no batch open means save at once; a save that asks again does not loop. Also the
// pure decisions: the first autosave's random delay within the interval (0: off), the merchant buy's room check made
// before the money, the experience sources that count as quest rewards, the rule defaults (Character:AutosaveIntervalS
// 45, Character:SaveOnQuestReward true) and the data migration that moves rows still at 300 to 45. The final saves'
// units (FinalScope, HS_UNIT in the zone) and the zone shutdown's own batch save at once inside their own unit, even
// inside an action's batch. The buy's room check is measured on a real InventoryProfile (a partial stack with no free
// slot, with an empty cursor, with one free general slot, a stack in a bag), and its refund pays back only when none
// of the charges were placed.

#include "common/database/database_update.h"
#include "common/dbcore.h"
#include "common/eq_constants.h"
#include "common/hs_db_unit.h"
#include "common/hs_save_policy.h"
#include "common/inventory_profile.h"
#include "common/item_data.h"
#include "common/item_instance.h"
#include "common/version.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class SavePolicyTest : public Test::Suite {
public:
	SavePolicyTest()
	{
		TEST_ADD(SavePolicyTest::NoBatchTest);
		TEST_ADD(SavePolicyTest::OneSavePerUnitTest);
		TEST_ADD(SavePolicyTest::NestedEventsJoinTest);
		TEST_ADD(SavePolicyTest::NoteSavedTest);
		TEST_ADD(SavePolicyTest::UnitsOffTest);
		TEST_ADD(SavePolicyTest::TwoActionsTest);
		TEST_ADD(SavePolicyTest::OwnUnitOwnBatchTest);
		TEST_ADD(SavePolicyTest::ReentrantSaveTest);
		TEST_ADD(SavePolicyTest::FinalScopeSavesNowTest);
		TEST_ADD(SavePolicyTest::DeathInsidePacketTest);
		TEST_ADD(SavePolicyTest::ShutdownBatchTest);
		TEST_ADD(SavePolicyTest::AutosaveDelayTest);
		TEST_ADD(SavePolicyTest::BuyRoomTest);
		TEST_ADD(SavePolicyTest::BuyRoomInventoryTest);
		TEST_ADD(SavePolicyTest::BuyRefundTest);
		TEST_ADD(SavePolicyTest::RewardSourceTest);
		TEST_ADD(SavePolicyTest::RuleDefaultsTest);
		TEST_ADD(SavePolicyTest::MigrationTest);
	}

	~SavePolicyTest() override { hs::save::SetSaver(nullptr); }

private:
	// Statements go to `sent` (the unit's own START TRANSACTION and COMMIT among them).
	struct Fake : DBcore {
		std::vector<std::string> sent;
		Fake()
		{
			SetStatementHookForTest([this](std::string_view q) -> uint32 {
				sent.emplace_back(q);
				return 0;
			});
		}
		size_t Count(std::string_view prefix) const
		{
			size_t n = 0;
			for (const auto& q : sent) {
				n += q.compare(0, prefix.size(), prefix) == 0;
			}
			return n;
		}
		size_t IndexOf(std::string_view prefix) const
		{
			for (size_t i = 0; i < sent.size(); ++i) {
				if (sent[i].compare(0, prefix.size(), prefix) == 0) {
					return i;
				}
			}
			return sent.size();
		}
	};

	// The zone's saver, standing in for Client::SaveNowFromBatch: one character_data write per save.
	struct Saves {
		std::vector<std::pair<uint32, std::string>> runs;
	};
	static void InstallSaver(Fake& db, Saves& saves)
	{
		hs::save::SetSaver([&db, &saves](uint32 id, std::string_view reasons) {
			saves.runs.emplace_back(id, std::string(reasons));
			db.QueryDatabase("UPDATE character_data SET exp = 1 WHERE id = " + std::to_string(id));
			hs::db::MarkFullSave(id);
			hs::save::NoteSaved(id); // as Client::Save does at its end
		});
	}

	void NoBatchTest()
	{
		TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 0);
		TEST_ASSERT(!hs::save::Request(7, "quest exp")); // the caller saves at once
		TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 0);
		{
			hs::save::BatchScope b;
			TEST_ASSERT(b.Owner());
			TEST_ASSERT(!hs::save::Request(0, "quest exp")); // no character, nothing to queue
		}
	}

	void OneSavePerUnitTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			hs::save::ActionScope a(db, "OP_TradeAcceptClick", 7, true);
			TEST_ASSERT(a.Owner() && a.BatchOwner());
			db.QueryDatabase("DELETE FROM inventory WHERE charid = 7 AND slot_id = 3000"); // the hand-in
			TEST_ASSERT(hs::save::Request(7, "quest exp"));
			TEST_ASSERT(hs::save::Request(7, "quest exp"));       // a second reward of the same quest
			TEST_ASSERT(hs::save::Request(7, "quest aa points")); // and AA points
			TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 1);
			TEST_ASSERT(saves.runs.empty()); // nothing until the action ends
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(saves.runs[0].first, (uint32) 7);
		TEST_ASSERT_EQUALS(saves.runs[0].second, std::string("quest exp, quest aa points"));
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("UPDATE character_data"), (size_t) 1);
		// the save is inside the unit, before its commit
		TEST_ASSERT(db.IndexOf("START TRANSACTION") < db.IndexOf("UPDATE character_data"));
		TEST_ASSERT(db.IndexOf("UPDATE character_data") < db.IndexOf("COMMIT"));
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 0);
		hs::save::SetSaver(nullptr);
	}

	void NestedEventsJoinTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			hs::save::ActionScope packet(db, "OP_TradeAcceptClick", 7, true);
			{
				// EVENT_TRADE inside the packet: joins its unit and its batch
				hs::save::ActionScope event(db, "npc event", 7, true);
				TEST_ASSERT(!event.Owner() && !event.BatchOwner());
				TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 1);
				hs::save::Request(7, "quest exp");
				hs::save::Request(8, "quest exp"); // a group member's split
			}
			TEST_ASSERT(saves.runs.empty()); // the event's end is not the action's
			{
				hs::save::ActionScope event(db, "player event", 7, true);
				hs::save::Request(7, "quest aa points");
			}
			TEST_ASSERT(saves.runs.empty());
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 2);
		TEST_ASSERT_EQUALS(saves.runs[0].first, (uint32) 7); // request order
		TEST_ASSERT_EQUALS(saves.runs[1].first, (uint32) 8);
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));
		hs::save::SetSaver(nullptr);
	}

	void NoteSavedTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			hs::save::ActionScope a(db, "OP_SetLevel", 7, true);
			hs::save::Request(7, "quest exp");
			hs::save::NoteSaved(7); // SetLevel's own Save ran after the request: it is done
			TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 0);
		}
		TEST_ASSERT(saves.runs.empty());
		{
			hs::save::ActionScope a(db, "OP_SetLevel", 7, true);
			hs::save::NoteSaved(7);             // a save before the request ...
			hs::save::Request(7, "quest exp"); // ... does not cover a change after it
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1);
		hs::save::SetSaver(nullptr);
	}

	void UnitsOffTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			hs::save::ActionScope packet(db, "OP_TradeAcceptClick", 7, false); // Hailstorm:UnitMode 0
			TEST_ASSERT(!packet.Owner());
			TEST_ASSERT(packet.BatchOwner()); // the batch does not need units
			{
				hs::save::ActionScope event(db, "npc event", 7, false);
				TEST_ASSERT(!event.BatchOwner());
				hs::save::Request(7, "quest exp");
				hs::save::Request(7, "quest exp");
			}
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 0); // autocommit, as before
		TEST_ASSERT_EQUALS(db.Count("UPDATE character_data"), (size_t) 1);
		hs::save::SetSaver(nullptr);
	}

	void TwoActionsTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		for (int i = 0; i < 2; ++i) {
			hs::save::ActionScope a(db, "OP_AAAction", 7, true);
			hs::save::Request(7, "aa purchase");
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 2); // one per action
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 2);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 2);
		hs::save::SetSaver(nullptr);
	}

	void OwnUnitOwnBatchTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			// a unit of its own (an action opened inside OutsideUnit) flushes its own batch into its own transaction
			hs::save::ActionScope outer(db, "OP_ZoneEntry", 7, true);
			db.QueryDatabase("UPDATE character_data SET zone_id = 1 WHERE id = 7");
			{
				hs::db::OutsideUnit out;
				hs::save::ActionScope inner(db, "own", 9, true);
				TEST_ASSERT(inner.Owner() && inner.BatchOwner());
				TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 2);
				hs::save::Request(9, "quest exp");
			}
			TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1);
			TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 1);
		}
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 2);
		hs::save::SetSaver(nullptr);
	}

	void ReentrantSaveTest()
	{
		int runs = 0;
		hs::save::SetSaver([&runs](uint32 id, std::string_view) {
			++runs;
			hs::save::Request(id, "again");   // the save raised an event that asked again: not run twice
			if (id < 9) {
				hs::save::Request(id + 1, "other"); // another character: runs in the same flush
			}
		});
		{
			hs::save::BatchScope b;
			hs::save::Request(7, "quest exp");
		}
		// 7, then 8 (asked by 7's save), then 9 (asked by 8's save); 7 and 8 are not saved again
		TEST_ASSERT_EQUALS(runs, 3);
		TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 0);
		hs::save::SetSaver(nullptr);
		{
			hs::save::BatchScope b;
			hs::save::Request(7, "no saver"); // without a saver the requests are dropped, nothing breaks
			TEST_ASSERT_EQUALS(b.Flush(), (size_t) 0);
		}
	}

	// MarkSaveNow as the zone has it: queued when Request takes it, else a save at once (the saver's body).
	static void MarkSaveNow(Fake& db, Saves& saves, uint32 id, const char* reason)
	{
		if (!hs::save::Request(id, reason)) {
			saves.runs.emplace_back(id, std::string("now: ") + reason);
			db.QueryDatabase("UPDATE character_data SET exp = 2 WHERE id = " + std::to_string(id));
			hs::db::MarkFullSave(id);
			hs::save::NoteSaved(id);
		}
	}

	void FinalScopeSavesNowTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			// the zone shutdown inside a world message: the final save is a unit of its own (OutsideUnit) and a
			// request inside it saves at once, inside that unit, not at the world message's end
			hs::save::ActionScope msg(db, "world message", 0, true);
			TEST_ASSERT(msg.BatchOwner());
			{
				hs::db::OutsideUnit       out;
				hs::save::FinalScope      fin(db, "zone shutdown save", 7, true);
				TEST_ASSERT(fin.Owner());
				TEST_ASSERT(!hs::save::Request(7, "quest exp")); // not queued
				MarkSaveNow(db, saves, 7, "quest exp");
				TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1);
				TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 0);
				{
					// a quest event raised inside the final save gets a batch of its own, flushed at its end
					hs::save::ActionScope ev(db, "player event", 7, true);
					TEST_ASSERT(!ev.Owner());      // joins the final save's unit
					TEST_ASSERT(ev.BatchOwner());  // but not the world message's batch
					TEST_ASSERT(hs::save::Request(7, "quest aa points"));
				}
				TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 2);
			}
			// both saves inside the final save's own transaction, committed before the world message's end
			TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
			TEST_ASSERT(db.IndexOf("UPDATE character_data") < db.IndexOf("COMMIT"));
			TEST_ASSERT_EQUALS(db.Count("UPDATE character_data"), (size_t) 2);
			// after it the world message batches again
			TEST_ASSERT(hs::save::Request(8, "quest exp"));
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 3);
		TEST_ASSERT_EQUALS(hs::save::Depth(), (size_t) 0);
		hs::save::SetSaver(nullptr);
	}

	void DeathInsidePacketTest()
	{
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			hs::save::ActionScope packet(db, "OP_Damage", 7, true);
			hs::save::Request(7, "quest exp"); // a reward earlier in the packet
			{
				hs::save::FinalScope death(db, "death", 7, true);
				TEST_ASSERT(!death.Owner()); // joins the packet's unit
				MarkSaveNow(db, saves, 7, "aa refund");
				TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1); // at once, inside the death
				TEST_ASSERT_EQUALS(saves.runs[0].second, std::string("now: aa refund"));
			}
			// that save covered the packet's earlier request too
			{
				hs::save::BatchScope join;
				TEST_ASSERT(!join.Owner());
				TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 0);
			}
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("START TRANSACTION"), (size_t) 1);
		TEST_ASSERT_EQUALS(db.Count("COMMIT"), (size_t) 1);
		hs::save::SetSaver(nullptr);
	}

	void ShutdownBatchTest()
	{
		// Zone::Shutdown's frame: no batching for the whole shutdown, and a batch of its own around the hook and the
		// final saves, which ends before the leases go
		Fake  db;
		Saves saves;
		InstallSaver(db, saves);
		{
			hs::save::ActionScope msg(db, "world message", 0, true);
			{
				hs::save::SaveNowScope now;
				{
					hs::save::BatchScope shutdown(true);
					TEST_ASSERT(hs::save::Request(7, "quest exp")); // HOOK_ZONE_SHUTDOWN's add-on reward
					TEST_ASSERT(hs::save::Request(9, "quest exp")); // a character the save loop does not reach
					{
						hs::db::OutsideUnit  out;
						hs::save::FinalScope fin(db, "zone shutdown save", 7, true);
						saves.runs.emplace_back(7, "shutdown"); // Client::Save of the loop
						hs::save::NoteSaved(7);
					}
					TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 1); // 7's request is covered
				}
				TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 2); // 9 saved as the batch ends, before the leases
				TEST_ASSERT_EQUALS(saves.runs[1].first, (uint32) 9);
				// after the leases are gone: at once
				TEST_ASSERT(!hs::save::Request(7, "late"));
			}
			TEST_ASSERT_EQUALS(hs::save::Pending(), (size_t) 0); // nothing left for the world message's end
		}
		TEST_ASSERT_EQUALS(saves.runs.size(), (size_t) 2);
		hs::save::SetSaver(nullptr);
	}

	void AutosaveDelayTest()
	{
		using hs::save::FirstAutosaveDelayMs;
		TEST_ASSERT_EQUALS(FirstAutosaveDelayMs(0, 0.5), (uint32) 0); // 0: no periodic save
		TEST_ASSERT_EQUALS(FirstAutosaveDelayMs(45000, 0.0), (uint32) 1);
		TEST_ASSERT_EQUALS(FirstAutosaveDelayMs(45000, 1.0), (uint32) 45000);
		TEST_ASSERT_EQUALS(FirstAutosaveDelayMs(45000, 0.5), (uint32) 22501);
		TEST_ASSERT(FirstAutosaveDelayMs(45000, 0.9999999) <= 45000);
		TEST_ASSERT_EQUALS(FirstAutosaveDelayMs(45000, -3.0), (uint32) 1);
		TEST_ASSERT_EQUALS(FirstAutosaveDelayMs(45000, 7.0), (uint32) 45000);
		// spread: 300 players zoning in at once land in every 4.5 s tenth of the interval
		int buckets[10] = {};
		for (int i = 0; i < 300; ++i) {
			auto d = FirstAutosaveDelayMs(45000, (i + 0.5) / 300.0);
			TEST_ASSERT(d >= 1 && d <= 45000);
			buckets[std::min(9, static_cast<int>(d / 4500))]++;
		}
		for (int b : buckets) {
			TEST_ASSERT_EQUALS(b, 30);
		}
	}

	void BuyRoomTest()
	{
		using hs::save::BuyHasRoom;
		using hs::save::BuyRoom;
		BuyRoom full; // bags full, cursor taken
		full.quantity     = 1;
		full.free_slot    = true; // FindFreeSlot gives the cursor ...
		full.cursor_slot  = true;
		full.cursor_empty = false; // ... which holds something
		TEST_ASSERT(!BuyHasRoom(full));
		BuyRoom none;
		none.quantity = 1;
		TEST_ASSERT(!BuyHasRoom(none)); // no slot at all
		BuyRoom cursor = full;
		cursor.cursor_empty = true;
		TEST_ASSERT(BuyHasRoom(cursor)); // an empty cursor takes it
		BuyRoom slot;
		slot.quantity  = 1;
		slot.free_slot = true;
		TEST_ASSERT(BuyHasRoom(slot));
		BuyRoom stack; // a stackable buy onto a stack with room, bags otherwise full
		stack.stackable  = true;
		stack.quantity   = 5;
		stack.stack_room = 5;
		TEST_ASSERT(BuyHasRoom(stack));
		stack.stack_room = 4; // the rest needs a slot
		TEST_ASSERT(!BuyHasRoom(stack));
		stack.free_slot = true;
		TEST_ASSERT(BuyHasRoom(stack));
		BuyRoom not_stackable = stack; // stack room counts only for a stackable item
		not_stackable.stackable  = false;
		not_stackable.stack_room = 20;
		not_stackable.free_slot  = false;
		TEST_ASSERT(!BuyHasRoom(not_stackable));
	}

	static EQ::ItemData Item(uint32 id, bool stackable, int16 stack_size = 1, uint8 item_class = EQ::item::ItemClassCommon)
	{
		EQ::ItemData d{};
		d.ID        = id;
		d.ItemClass = item_class;
		d.Slots     = 0xffffffff;
		d.Stackable = stackable;
		d.StackSize = stack_size;
		d.Size      = 1;
		std::strncpy(d.Name, "probe", sizeof(d.Name) - 1);
		if (item_class == EQ::item::ItemClassBag) {
			d.BagSlots = 10;
			d.BagSize  = 4;
		}
		return d;
	}

	void BuyRoomInventoryTest()
	{
		using hs::save::BuyHasRoom;
		using hs::save::MeasureBuyRoom;
		const auto arrows = Item(5001, true, 20);
		const auto filler = Item(5002, false);
		const auto bag    = Item(5003, false, 1, EQ::item::ItemClassBag);
		const hs::save::StackCompatible any; // no shroud rule in the test

		// bags full but for a partial stack (15 of 20), cursor holding something; buy 10
		auto make = [&](bool cursor_taken, bool one_free) {
			auto inv = std::make_unique<EQ::InventoryProfile>();
			inv->SetInventoryVersion(EQ::versions::MobVersion::Client);
			inv->PutItem(EQ::invslot::GENERAL_BEGIN, EQ::ItemInstance(&arrows, 15));
			for (int16 i = EQ::invslot::GENERAL_BEGIN + 1; i <= EQ::invslot::GENERAL_END; i++) {
				// the free one low: FindFreeSlot looks at general 9 and 10 only with House of Thule on
				if (one_free && i == EQ::invslot::GENERAL_BEGIN + 1) {
					continue;
				}
				inv->PutItem(i, EQ::ItemInstance(&filler, 1));
			}
			if (cursor_taken) {
				inv->PutItem(EQ::invslot::slotCursor, EQ::ItemInstance(&filler, 1));
			}
			return inv;
		};
		const EQ::ItemInstance buy10(&arrows, 10);
		const EQ::ItemInstance buy5(&arrows, 5);
		{
			auto inv = make(true, false); // partial stack, no free slot
			auto r   = MeasureBuyRoom(*inv, buy10, 1, any);
			TEST_ASSERT_EQUALS(r.stack_room, (uint32) 5);
			TEST_ASSERT(r.cursor_slot && !r.cursor_empty);
			TEST_ASSERT(!BuyHasRoom(r)); // refused before the money
			TEST_ASSERT(BuyHasRoom(MeasureBuyRoom(*inv, buy5, 1, any))); // all of it fits on the stack
			// a stack the shroud rule keeps apart is no room
			auto never = [](const EQ::ItemInstance*, const EQ::ItemInstance*) { return false; };
			TEST_ASSERT_EQUALS(MeasureBuyRoom(*inv, buy5, 1, never).stack_room, (uint32) 0);
			TEST_ASSERT(!BuyHasRoom(MeasureBuyRoom(*inv, buy5, 1, never)));
		}
		{
			auto inv = make(false, false); // partial stack, the cursor empty: the rest goes to the cursor
			auto r   = MeasureBuyRoom(*inv, buy10, 1, any);
			TEST_ASSERT(r.cursor_slot && r.cursor_empty);
			TEST_ASSERT(BuyHasRoom(r));
		}
		{
			auto inv = make(true, true); // partial stack plus one free general slot
			auto r   = MeasureBuyRoom(*inv, buy10, 1, any);
			TEST_ASSERT(r.free_slot && !r.cursor_slot);
			TEST_ASSERT(BuyHasRoom(r));
			const EQ::ItemInstance one(&filler, 1); // a non-stacking buy takes the free slot too
			TEST_ASSERT(BuyHasRoom(MeasureBuyRoom(*inv, one, 1, any)));
		}
		{
			auto inv = make(true, false);
			const EQ::ItemInstance one(&filler, 1); // full bags, cursor taken: a non-stacking buy is refused
			TEST_ASSERT(!BuyHasRoom(MeasureBuyRoom(*inv, one, 1, any)));
		}
		{
			// the stack inside a bag (TryStacking's second pass); the general slots and the bag otherwise full
			EQ::InventoryProfile inv;
			inv.SetInventoryVersion(EQ::versions::MobVersion::Client);
			inv.PutItem(EQ::invslot::GENERAL_BEGIN, EQ::ItemInstance(&bag, 1));
			for (int16 i = EQ::invslot::GENERAL_BEGIN + 1; i <= EQ::invslot::GENERAL_END; i++) {
				inv.PutItem(i, EQ::ItemInstance(&filler, 1));
			}
			for (uint8 j = EQ::invbag::SLOT_BEGIN; j < bag.BagSlots; j++) {
				const int16 slot = EQ::InventoryProfile::CalcSlotId(EQ::invslot::GENERAL_BEGIN, j);
				inv.PutItem(slot, j == 3 ? EQ::ItemInstance(&arrows, 12) : EQ::ItemInstance(&filler, 1));
			}
			inv.PutItem(EQ::invslot::slotCursor, EQ::ItemInstance(&filler, 1));
			TEST_ASSERT_EQUALS(hs::save::BuyStackRoom(inv, buy5, any), (uint32) 8);
			TEST_ASSERT(BuyHasRoom(MeasureBuyRoom(inv, buy5, 1, any)));
			TEST_ASSERT(!BuyHasRoom(MeasureBuyRoom(inv, buy10, 1, any)));
		}
	}

	void BuyRefundTest()
	{
		using hs::save::BuyRefund;
		TEST_ASSERT_EQUALS(BuyRefund(1234, 10, 10), (uint64) 1234); // nothing placed: all of it back
		TEST_ASSERT_EQUALS(BuyRefund(1234, 1, 1), (uint64) 1234);   // a non-stacking item (TryStacking left it)
		TEST_ASSERT_EQUALS(BuyRefund(1234, 10, 5), (uint64) 0);     // 5 merged into a stack: no free items
		TEST_ASSERT_EQUALS(BuyRefund(0, 10, 10), (uint64) 0);
	}

	void RewardSourceTest()
	{
		using hs::save::IsQuestRewardSource;
		TEST_ASSERT(IsQuestRewardSource(ExpSource::Quest));
		TEST_ASSERT(IsQuestRewardSource(ExpSource::Task));
		TEST_ASSERT(!IsQuestRewardSource(ExpSource::Kill)); // kill exp waits for the autosave (or the snapshot)
		TEST_ASSERT(!IsQuestRewardSource(ExpSource::GM));
		TEST_ASSERT(!IsQuestRewardSource(ExpSource::Death));
		TEST_ASSERT(!IsQuestRewardSource(ExpSource::Resurrection));
		TEST_ASSERT(!IsQuestRewardSource(ExpSource::LDoNChest));
		TEST_ASSERT(!IsQuestRewardSource(ExpSource::Sacrifice));
	}

	void RuleDefaultsTest()
	{
		int  autosave = -1;
		int  save_on  = -1;
		auto name     = [](const char* c, const char* r) { return std::string(c) + ":" + r; };
#define RULE_INT(cat, rule, default_value, notes) \
	if (name(#cat, #rule) == "Character:AutosaveIntervalS") autosave = (default_value);
#define RULE_BOOL(cat, rule, default_value, notes) \
	if (name(#cat, #rule) == "Character:SaveOnQuestReward") save_on = (default_value) ? 1 : 0;
#include "common/ruletypes.h"
		TEST_ASSERT_EQUALS(autosave, 45);
		TEST_ASSERT_EQUALS(save_on, 1);
	}

	void MigrationTest()
	{
		const ManifestEntry* e   = nullptr;
		int                  top = 0;
		for (const auto& m : manifest_entries_custom) {
			top = std::max(top, m.version);
			if (m.description.find("autosave_interval_45s") != std::string::npos) {
				e = &m;
			}
		}
		TEST_ASSERT(e != nullptr);
		if (!e) {
			return;
		}
		TEST_ASSERT_EQUALS(top, CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(e->phase == MigrationPhase::Data);
		TEST_ASSERT(!e->content_schema_update);
		TEST_ASSERT_EQUALS(e->condition, std::string("not_empty"));
		TEST_ASSERT_EQUALS(e->check, std::string(hs::save::kAutosaveMigrationCheck));
		TEST_ASSERT_EQUALS(e->sql, std::string(hs::save::kAutosaveMigrationSql));
		// only rows still at the stock 300: an operator's own value stays
		TEST_ASSERT(e->sql.find("`rule_value` = '300'") != std::string::npos);
		TEST_ASSERT(e->sql.find("SET `rule_value` = '45'") != std::string::npos);
		TEST_ASSERT(e->sql.find("'Character:AutosaveIntervalS'") != std::string::npos);
		TEST_ASSERT(e->check.find("`rule_value` = '300'") != std::string::npos);
	}
};
