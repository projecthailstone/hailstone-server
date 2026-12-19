#pragma once

// The save policy (docs/server/world-ha.md 7, slice W5-6).
//
// "A full Save at the end of the unit": Client::MarkSaveNow(reason) asks for a full Client::Save of its character,
// and the action it runs in (a client packet, a world message, a quest event, the client's tick) runs that Save once,
// at its end, before its unit's fence and commit. Several rewards in one hand-in cost one Save. The batch is kept
// whatever Hailstorm:UnitMode is: with units off it still runs one Save per action instead of one per reward.
//
// The batch nests the way units do: an action opened inside another one (a quest event inside a packet) joins the
// outer batch; one that owns its unit (a unit of its own, Hailstorm:UnitMode 1 or more) has a batch of its own, so its
// saves run inside its own transaction. A request with no batch open on the thread is not queued: the caller saves at
// once (Request returns false). So is a request inside a SaveNowScope (a final save's unit, FinalScope: ~Client,
// OnDisconnect, the zone shutdown and ghost saves, a death, a bot or merc save), even when that site runs inside an
// action's batch: its save runs at once, inside that site's own unit, and not at the end of the outer action (which,
// for a zone shutdown, comes after the leases are gone).
//
// Also here, as pure functions for the tests: the first autosave's delay (a random time within the interval, so the
// saves of the players who zoned in together spread over it), the merchant buy's room decision (made before the
// money is taken), and which experience sources count as quest rewards (Character:SaveOnQuestReward).

#include "common/hs_db_unit.h"
#include "common/types.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class DBcore;
namespace EQ {
class InventoryProfile;
class ItemInstance;
} // namespace EQ

namespace hs::save {

// Runs the full save of one character for a flush. `reasons` lists what asked for it ("quest exp, aa purchase").
// Per thread: each zone thread sets it at its boot, as it installs its fence (it finds the client by character id in
// its own entity list; a character no longer in the zone is skipped).
using Saver = std::function<void(uint32 character_id, std::string_view reasons)>;
void SetSaver(Saver saver);

// Asks for a full save of the character at the end of this thread's open batch. Returns true when it was queued (a
// batch is open), false when there is none and the caller must save now. A second request for the same character in
// one batch adds its reason only.
bool Request(uint32 character_id, std::string_view reason);

// A full save of the character ran (Client::Save reached its end): what was asked before it in the open batches is
// done. A request made after it still runs at the flush.
void NoteSaved(uint32 character_id);

// Requests waiting in this thread's innermost batch (tests, logs).
size_t Pending();
// Batches open on this thread (tests).
size_t Depth();

// No batching inside this scope: a request returns false (save at once) until it ends. An action opened inside it
// (a quest event raised by a death) gets a batch of its own. Requests already queued in the outer batches stay there;
// a save that runs inside still covers them (NoteSaved).
class SaveNowScope {
public:
	SaveNowScope();
	~SaveNowScope();
	SaveNowScope(const SaveNowScope&)            = delete;
	SaveNowScope& operator=(const SaveNowScope&) = delete;
};

// The batch of one action. A scope with `own` true, or opened when no batch is open, owns a batch and flushes it at
// its end: each requested character once, in request order. Otherwise it joins the open one and does nothing.
class BatchScope {
public:
	explicit BatchScope(bool own = false);
	~BatchScope();
	BatchScope(const BatchScope&)            = delete;
	BatchScope& operator=(const BatchScope&) = delete;

	bool Owner() const { return owner_; }
	// Runs the saves now (the destructor then has nothing left). Returns how many saves ran.
	size_t Flush();

private:
	bool owner_ = false;
};

// An action's unit and its batch together: the batch flushes first, so its saves are inside the unit and commit (or
// roll back) with it. The batch is a batch of its own when the unit is (Owner()), and joins otherwise.
class ActionScope {
public:
	ActionScope(DBcore& db, std::string_view label, uint32 character_id, bool units_on);
	ActionScope(const ActionScope&)            = delete;
	ActionScope& operator=(const ActionScope&) = delete;

	bool Owner() const { return unit_.Owner(); }
	bool BatchOwner() const { return batch_.Owner(); }

private:
	hs::db::UnitScope unit_;  // destroyed last: commits after the batch's saves
	BatchScope        batch_;
};

// A final save's unit (HS_UNIT in the zone): the unit, and no batching inside it, so a MarkSaveNow there saves at once
// inside this unit (see SaveNowScope).
class FinalScope {
public:
	FinalScope(DBcore& db, std::string_view label, uint32 character_id, bool units_on);
	FinalScope(const FinalScope&)            = delete;
	FinalScope& operator=(const FinalScope&) = delete;

	bool Owner() const { return unit_.Owner(); }
	// Ends the unit now (UnitScope::Close); no batching until the scope ends all the same.
	hs::db::UnitOutcome Close() { return unit_.Close(); }

private:
	SaveNowScope      now_;  // destroyed last
	hs::db::UnitScope unit_;
};

// ---- pure decisions -------------------------------------------------------------------------------------------------

// The first autosave after a zone-in: a time in [1 ms, interval_ms] picked by `random_unit` in [0, 1). 0 when the
// interval is 0 (no periodic save: the timer stays off).
uint32 FirstAutosaveDelayMs(uint32 interval_ms, double random_unit);

// The room check of a merchant buy, before the money is taken (world-ha.md 7: "the room checks move before
// TakeMoneyFromPP"). The buy fits when the first stack TryStacking would use takes the whole quantity
// (`stack_room` charges free in it), or there is a free slot for it (`free_slot`; the cursor counts only when it is
// empty, `cursor_slot` says the free slot found is the cursor and `cursor_empty` whether it is).
struct BuyRoom {
	bool   stackable      = false;
	uint32 quantity       = 0;
	uint32 stack_room     = 0;     // free charges in the first stack of the same item that has any (0: none)
	bool   free_slot      = false; // FindFreeSlot found a slot
	bool   cursor_slot    = false; // ... and it is the cursor
	bool   cursor_empty   = true;
};
bool BuyHasRoom(const BuyRoom& r);

// Fills a BuyRoom from the inventory, the way the buy places the item after the money: the first stack of the same
// item with room, general slots then the bags in them (Client::TryStacking's order; `compatible` is
// Client::ShroudStacksCompatible), and InventoryProfile::FindFreeSlot(false, true, size) for the rest.
using StackCompatible = std::function<bool(const EQ::ItemInstance* stack, const EQ::ItemInstance* item)>;
uint32  BuyStackRoom(EQ::InventoryProfile& inv, const EQ::ItemInstance& item, const StackCompatible& compatible);
BuyRoom MeasureBuyRoom(EQ::InventoryProfile& inv, const EQ::ItemInstance& item, uint8 size,
                       const StackCompatible& compatible);

// The money back when a buy's placement still fails after it was paid: the whole price only when nothing was placed
// (the item still has the charges it had before the placement); 0 when TryStacking already merged some of them into
// a stack (the player has those, the price stays paid as stock kept it).
uint64 BuyRefund(uint64 price, int16 charges_before, int16 charges_after);

// Experience from these sources is a quest reward: a full save at the end of the action when
// Character:SaveOnQuestReward is on. Takes ExpSource (common/eq_constants.h) as an int.
bool IsQuestRewardSource(int exp_source);

// The data migration that moves Character:AutosaveIntervalS rows still at the stock 300 to 45 (manifest entry text,
// shared with the test).
inline constexpr const char* kAutosaveMigrationCheck =
	"SELECT `rule_name` FROM `rule_values` WHERE `rule_name` = 'Character:AutosaveIntervalS' AND `rule_value` = '300'";
inline constexpr const char* kAutosaveMigrationSql =
	"UPDATE `rule_values` SET `rule_value` = '45' WHERE `rule_name` = 'Character:AutosaveIntervalS' AND "
	"`rule_value` = '300';";

} // namespace hs::save
