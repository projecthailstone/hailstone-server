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

// Units: all-or-nothing DB writes, one per action (docs/server/world-ha.md 6, slice W5-5b, Hailstorm:UnitMode 1).
//
// A unit is a flag on a connection (DBcore). It begins a transaction lazily, at the first write statement (INSERT,
// UPDATE, DELETE, REPLACE, CALL after leading comments), and commits when the action ends; an action that writes
// nothing costs nothing. Inside a unit the code's own transaction calls nest: begin and commit (strict or not) are
// no-ops that succeed, a rollback fails the whole unit. DDL in a begun unit is refused (it would commit it). A unit
// fails on a lost connection, a lock wait timeout, a deadlock, a refused DDL, a rollback asked for by the code, an
// add-on call stopped by its time budget, or any error inside a strict section; a failed unit writes nothing more
// and rolls back at its end. Ordinary statement errors (a duplicate key) do not fail it: MariaDB undoes only that
// statement, as without units.
//
// Where units open (world-ha.md 6.2): one per client packet, world message, quest event, autosave, ~Client,
// OnDisconnect, bot and merc save, and a catch-all per zone tick for the writes that belong to no action. An action
// unit opened while the catch-all is open first commits what the catch-all wrote, and the catch-all resumes after it.
// An action opened inside an action joins it.
//
// The fence (W5-5c, UnitMode 2; world-ha.md 6.4): just before a begun unit commits, each character participant this
// zone holds a lease for is checked against hs_character_online by its token (one row must change; its unit_seq goes
// up by one, and its save_seq too when the unit ran a full Save), and each other character participant must have no
// live held lease; any zone participant goes to the fence's zone check (zone-state.md 9.2, S5-13). A failed check
// rolls the whole unit back. The checks run on the unit's own connection, in its transaction, so the row locks they
// take hold a concurrent MoveLeases or acquire until the commit.
//
// Poison (W5-5d, UnitMode 3; world-ha.md 6.5): when an action unit fails (rolled back, or its writes refused before it
// could begin), every character participant loaded here is poisoned: a per-process set of character ids, kept until
// the session ends (~Client) or is retired by a ghost hand-over. Touch refuses every later write for a poisoned
// character, a unit opened for it does not add it (its partner's writes in the same unit go through), the zone makes
// its Save a no-op, drops its packets and kicks it, and one hs_audit_log row records what the unit tried to move (the
// zone writes it on the lease worker's connection, after the rollback). A character write with only the tick's
// catch-all open fails the catch-all in mode 3 and is refused. RefuseInUnit refuses one character's writes in the open
// unit only: a session retired by a ghost hand-over (its character's new session holds the lease now).

#include "common/types.h"

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

class DBcore;

namespace hs::db {

enum class StatementKind : std::uint8_t {
	Read,  // anything that is not a write or DDL: SELECT, SHOW, SET, transaction control ...
	Write, // INSERT, UPDATE, DELETE, REPLACE, CALL: begins a unit's transaction
	LockingRead, // SELECT ... FOR UPDATE / FOR SHARE / LOCK IN SHARE MODE: begins it too, so the row lock is held to
	             // the unit's end (autocommit would release it at once); not counted as a write, runs after a failure
	Ddl,   // CREATE, ALTER, DROP, TRUNCATE, RENAME, LOCK, UNLOCK, GRANT, REVOKE: commits an open transaction
};

// The first keyword after whitespace and comments (-- ..., # ..., /* ... */), case ignored; for a SELECT (or WITH,
// or a parenthesized query) also its locking clause.
StatementKind ClassifyStatement(std::string_view sql);

// Errors that fail a unit wherever they happen: the connection is gone, a lock wait timed out, a deadlock (MariaDB
// has rolled the transaction back already), an interrupted query or a failed commit.
bool IsUnitFatalError(uint32 error_number);

// An item slot a unit wrote (SaveInventory, UpdateInventorySlot, DeleteInventorySlot): the slot's new content. item_id
// 0 is a delete. For the poison audit: what a failed unit tried to move.
struct ItemNote {
	uint32 character_id = 0;
	int32  slot         = 0;
	uint32 item_id      = 0;
	int32  charges      = 0;
};
// The coin a unit wrote for a character (SaveCharacterCurrency): carried, bank and cursor.
struct CoinNote {
	uint32 character_id = 0;
	uint32 platinum = 0, gold = 0, silver = 0, copper = 0;
	uint32 platinum_bank = 0, gold_bank = 0, silver_bank = 0, copper_bank = 0;
	uint32 platinum_cursor = 0, gold_cursor = 0, silver_cursor = 0, copper_cursor = 0;
};
constexpr size_t kMaxNotes = 128; // per segment; more are counted, not kept

enum class UnitKind : std::uint8_t { Action, CatchAll };

// One connection's unit. DBcore objects that share a handle (SetMySQL) share it, since they share the session.
struct UnitState {
	bool                  open           = false;
	UnitKind              kind           = UnitKind::Action;
	bool                  begun          = false; // START TRANSACTION sent
	bool                  failed         = false;
	bool                  suspended      = false; // OutsideUnit: statements run as if no unit were open
	bool                  in_catch_all   = false; // an action opened inside the catch-all; the catch-all resumes after it
	int                   strict_depth   = 0;     // nested strict sections (TransactionBeginStrict) inside the unit
	std::string           label;
	std::string           reason;                 // why it failed
	std::vector<uint32>   participants;           // character ids, in the order they came
	std::vector<uint32>   full_saves;             // characters whose full Client::Save ran in it (save_seq, W5-5c)
	std::vector<std::pair<uint32, uint32>> zones; // zone participants (zone id, instance): zone-owned tables (S5-13)
	std::vector<uint32>   refused;                // characters whose writes this unit refuses (W5-5d): never participants
	std::vector<ItemNote> items;                // what the segment tried to write to item slots (the poison audit)
	std::vector<CoinNote> coins;                // and to coin
	std::vector<uint32>   corpse_owners;        // owners of the player corpses the segment wrote (TouchCorpse)
	bool                  attempted      = false; // a write or DDL came in this segment (sent or refused)
	uint32                notes_dropped  = 0;     // item and coin notes past kMaxNotes
	uint32                writes         = 0;
	uint64                quest_us       = 0;     // quest and add-on event time inside the unit
	int                   quest_depth    = 0;
	std::thread::id       thread;                 // only the opening thread's statements belong to the unit
	std::chrono::steady_clock::time_point opened_at;
	std::chrono::steady_clock::time_point begun_at;
	std::shared_ptr<UnitState>            outer;  // a unit opened inside OutsideUnit: the suspended one, resumed after
};


// What one unit (or one catch-all segment) did, for the log and the counters.
struct UnitOutcome {
	bool                started   = false; // there was a unit to end
	UnitKind            kind      = UnitKind::Action;
	bool                begun     = false;
	bool                committed = false;
	bool                failed    = false;
	std::string         label;
	std::string         reason;
	std::vector<uint32> participants;
	uint32              writes    = 0;
	uint64              hold_us   = 0; // from the begin to the commit or rollback: how long its row locks were held
	uint64              quest_us  = 0;
	bool                fence_failed = false; // rolled back by the fence (W5-5c)
	uint32              fenced       = 0;     // participants the fence checked (held, offline and zones)
	bool                attempted    = false; // a write or DDL came in (W5-5d: a unit whose begin failed poisons too)
	std::vector<ItemNote> items;              // what it tried to write (W5-5d's audit)
	std::vector<CoinNote> coins;
	uint32              notes_dropped = 0;    // notes past kMaxNotes
	std::vector<uint32> corpse_owners;        // owners of the player corpses it wrote (W5-5d: stale after a rollback)
	std::vector<uint32> poisoned;             // filled by ReportOutcome: the characters it poisoned (W5-5d)
};

// Counters since the last summary (per thread: each zone thread has its own connection and units).
struct UnitStats {
	uint64      opened              = 0;
	uint64      begun               = 0;
	uint64      committed           = 0;
	uint64      failed              = 0; // action units rolled back
	uint64      catch_all_begun     = 0;
	uint64      catch_all_failed    = 0;
	uint64      ddl_refused         = 0;
	uint64      catch_all_touches   = 0; // character writes with no action unit open (a bug: logged with the site)
	uint64      quest_us_begun      = 0; // quest time inside units that held a transaction
	uint64      quest_us_max        = 0;
	std::string quest_us_max_label;
	uint64      hold_us_max         = 0;
	std::string hold_us_max_label;
	uint64      fence_checks        = 0; // participants checked by the fence (W5-5c)
	uint64      fence_failed        = 0; // units the fence rolled back
	uint64      poisoned            = 0; // characters poisoned (W5-5d)
	uint64      refused_writes      = 0; // character writes refused for a poisoned or refused character
};
UnitStats& Stats();
// Logs one [units] summary line when anything happened since the last one, and resets the counters. Returns the line.
std::string LogStatsSummary(int seconds);

// Logs the outcome (a failure always, a long hold once over 250 ms) and counts it. DBcore calls it for every unit
// and catch-all segment it ends. With poison on (Fence::PoisonOn, UnitMode 3) a failed action unit (or segment) that
// wrote or tried to poisons its character participants loaded here and hands the outcome to Fence::Poisoned.
// Returns the characters it poisoned.
std::vector<uint32> ReportOutcome(const UnitOutcome& outcome);

// The connection whose unit this thread opened last, or nullptr.
DBcore* CurrentUnitDb();

// Opens a unit for the scope's life. With enabled false (UnitMode 0) it does nothing. Owner() is false when a unit
// was already open on the connection (the scope joined it) or the connection is inside a strict transaction that
// is not a unit's.
class UnitScope {
public:
	UnitScope(DBcore& db, std::string_view label, uint32 character_id = 0, UnitKind kind = UnitKind::Action,
	          bool enabled = true);
	~UnitScope();
	UnitScope(const UnitScope&)            = delete;
	UnitScope& operator=(const UnitScope&) = delete;

	bool Owner() const { return owner_; }
	// Ends the unit now (the destructor then does nothing). The outcome is also logged and counted.
	UnitOutcome Close();

private:
	DBcore* db_    = nullptr;
	DBcore* prev_  = nullptr;
	bool    owner_ = false;
};

// The safety net before a character write (world-ha.md 6.3): adds the character to this thread's open action unit.
// Returns false when the write must not happen: a poisoned character (anywhere), a character this unit refuses
// (RefuseInUnit), or (poison on) a write with only the catch-all open, which also fails the catch-all. A character
// write that only the catch-all covers is logged with its call site, once per site.
bool Touch(uint32 character_id, std::source_location where = std::source_location::current());

// The same safety net before a player corpse write (SaveCharacterCorpse, UpdateCharacterCorpse). A corpse is written
// by the zone it lies in, usually while its owner is loaded in another zone (a rez, a consent, a decay, a drag), so
// its owner is not a character participant of the unit (the lease fence would refuse every such write): the corpse's
// zone is a zone participant instead (zone-state.md 9.2: a corpse looted on a zombie is the zone fence's case).
// Returns what Touch returns for the owner (W5-5d's poison).
bool TouchCorpse(uint32 character_id, uint32 zone_id, uint32 instance_id,
	std::source_location where = std::source_location::current());

// ---- poison (W5-5d; world-ha.md 6.5) -------------------------------------------------------------------------------

// The process's poisoned characters. Poison() is ReportOutcome's; the zone clears a character when its session ends
// (~Client) or is retired by a ghost hand-over. PoisonedCount() is one atomic load, for the fast path.
void   Poison(uint32 character_id);
bool   IsPoisoned(uint32 character_id);
void   ClearPoison(uint32 character_id);
size_t PoisonedCount();
inline bool PoisonedHere(uint32 character_id) { return character_id && PoisonedCount() && IsPoisoned(character_id); }
// Any of them is poisoned here. A two-party transfer (a trade's accept, a bazaar buy, a barter sale) checks both sides
// before it moves anything: a poisoned side's writes are refused while the other side's commit, so a transfer that
// went on would give one side the items without taking them from the other (world-ha.md 6.12).
inline bool AnyPoisonedHere(std::initializer_list<uint32> character_ids)
{
	if (!PoisonedCount()) {
		return false;
	}
	for (const uint32 id : character_ids) {
		if (PoisonedHere(id)) {
			return true;
		}
	}
	return false;
}

// Refuses the character's writes in this thread's open action unit (and drops it from the participants): a ghost's
// retired session, whose character's new session holds the lease. No-op without an action unit.
void RefuseInUnit(uint32 character_id);

// What the open action unit wrote to an item slot or to coin, for the audit row of a unit that fails (no-op without an
// action unit). Called by the save functions after their Touch passed.
void NoteItem(uint32 character_id, int32 slot, uint32 item_id, int32 charges);
void NoteCoin(const CoinNote& coin);

// The poison audit (one hs_audit_log row per failed unit, world-ha.md 6.5): `before` holds this JSON:
//   {"unit":"<label>","reason":"<why>","characters":[26,27],"items":[{"character":26,"slot":23,"item":1001,
//    "charges":1},...],"coin":[{"character":26,"platinum":..,"gold":..,...}],"notes_dropped":0}
// items are the slot contents the unit tried to write (item 0: a delete), coin the totals it tried to save.
std::string PoisonAuditJson(const UnitOutcome& outcome);

// The message a poisoned client is kicked with.
constexpr const char* kPoisonKickMessage = "Your last action could not be saved. Please log in again.";

// Fails this thread's open unit (an add-on call stopped by its time budget). No-op without one.
void FailCurrentUnit(std::string_view reason);

// A full Client::Save ran for the character in this thread's open action unit: the fence bumps its save_seq as well
// (world-ha.md 6.4). Also makes it a participant. No-op without an action unit.
void MarkFullSave(uint32 character_id);

// The unit wrote a zone-owned table (zone-state.md 9.2): the zone is a participant, checked by Fence::CheckZone at
// commit (S5-13 fills the check in). Works in the catch-all too. No-op without a unit.
void AddZoneParticipant(uint32 zone_id, uint32 instance_id);

// ---- the fence at commit (W5-5c; world-ha.md 6.4) ------------------------------------------------------------------

// What the fence asks of the zone about one character participant.
struct HeldLease {
	enum class Kind : std::uint8_t {
		NotHere,  // this zone does not have the character loaded: it must have no live held lease anywhere
		Held,     // loaded here with a confirmed lease: fenced by holder, epoch and token
		NoLease,  // loaded here without a lease (Hailstorm:LeaseMode 0, or the lease worker failed open): not fenced
	} kind = Kind::NotHere;
	std::string holder_id;
	uint64      holder_epoch = 0;
	uint64      lease_token  = 0;
};

// The statements the fence sends, inside the unit's transaction (DBcore implements it on the unit's connection).
using FenceRow = std::vector<std::optional<std::string>>;
class FenceConnection {
public:
	virtual ~FenceConnection() = default;
	// The error number (0: success); `affected` the rows changed.
	virtual uint32 Exec(std::string_view sql, uint64& affected) = 0;
	// The error number (0: success); `rows` the result.
	virtual uint32 Select(std::string_view sql, std::vector<FenceRow>& rows) = 0;
	virtual std::string Escape(std::string_view s) = 0;
};

// The zone's side of the fence, one per zone thread (SetFence). zone/zone_fence.cpp is the zone's.
class Fence {
public:
	virtual ~Fence() = default;
	// Fencing is on (Hailstorm:UnitMode 2 or more), read at each commit.
	virtual bool On() = 0;
	virtual HeldLease Held(uint32 character_id) = 0;
	// A live lease of this holder and epoch with this token, found by the offline check, is one this zone gave up a
	// moment ago (a logout whose release the lease worker has not run yet): not another session's.
	virtual bool OwnReleased(uint32 character_id, std::string_view holder_id, uint64 holder_epoch, uint64 token)
	{
		return false;
	}
	virtual uint32 HolderDeadS() { return 15; }
	// The zone participant's check (zone-state.md 9.2): S5-13 compares hs_zone_owner's epoch with the zone's. Until
	// then every zone passes.
	virtual bool CheckZone(FenceConnection& conn, uint32 zone_id, uint32 instance_id, std::string& why) { return true; }
	// After the commit: the lease's new sequences, for the Client (zone-state.md 7.5, 9.4).
	virtual void Committed(uint32 character_id, uint64 lease_token, uint64 unit_seq, uint64 save_seq) {}

	// ---- poison (W5-5d) ----
	// Poisoning is on (Hailstorm:UnitMode 3), read at each failed unit and each catch-all Touch.
	virtual bool PoisonOn() { return false; }
	// The character is loaded here (only those are poisoned: an offline participant, a parcel's receiver, has no
	// memory here to diverge).
	virtual bool LoadedHere(uint32 character_id) { return Held(character_id).kind != HeldLease::Kind::NotHere; }
	// After the rollback, with the poisoned characters in outcome.poisoned: the zone kicks them (next tick) and writes
	// the audit row. Called with the unit's connection locked: it must not use that connection.
	virtual void Poisoned(const UnitOutcome& outcome) {}
	// After the rollback of a failed action unit (poison on) that poisoned anyone or wrote a player corpse: the zone's
	// player corpses of outcome.poisoned and outcome.corpse_owners (and those a poisoned client is looting) no longer
	// match their rows; the zone marks them stale (no save, no loot) and reloads them from the DB. Same lock rule as
	// Poisoned.
	virtual void StaleCorpses(const UnitOutcome& outcome) {}
};
// This thread's fence (nullptr: none, the unit commits unfenced). The zone sets it on each zone thread at start.
void SetFence(Fence* fence);
Fence* CurrentFence();

struct FenceSeq {
	uint32 character_id = 0;
	uint64 lease_token  = 0;
	uint64 unit_seq     = 0;
	uint64 save_seq     = 0;
};
struct FenceResult {
	bool                  ok      = true;
	std::string           reason; // the first failed check
	uint32                checked = 0;
	std::vector<FenceSeq> seqs;   // the held participants' new sequences (applied after the commit)
};
// Runs every check of one unit, in order: held characters, other characters, zones. Stops at the first failure.
FenceResult RunFence(
	Fence& fence, FenceConnection& conn, const std::vector<uint32>& participants, const std::vector<uint32>& full_saves,
	const std::vector<std::pair<uint32, uint32>>& zones
);

// The statements (tests read them).
std::string FenceHeldSql(std::string_view escaped_holder_id, uint64 epoch, uint32 character_id, uint64 token,
	bool full_save);
std::string FenceSeqSql(uint32 character_id);
std::string FenceOfflineSql(uint32 character_id, uint32 holder_dead_s);

// Quest or add-on event time inside the open unit (outermost event only).
class QuestTime {
public:
	QuestTime();
	~QuestTime();
	QuestTime(const QuestTime&)            = delete;
	QuestTime& operator=(const QuestTime&) = delete;

private:
	DBcore*                               db_ = nullptr;
	std::chrono::steady_clock::time_point start_;
};

// Runs its scope outside this thread's unit: what the unit wrote so far is committed (or rolled back if it failed)
// first, statements then run without a unit (DDL included), and the unit carries on afterwards as a fresh segment.
// A UnitScope opened inside it is a unit of its own (it does not join the suspended one), with its own commit: so an
// action that writes for many characters can give each its own unit (Zone::Shutdown's saves), and ~Client can commit
// its final save before it posts the lease release. A failure inside it (FailCurrentUnit) does not fail the
// suspended unit. For add-on on_load/on_reload and migrations, quest reloads (world-ha.md 6.3).
class OutsideUnit {
public:
	OutsideUnit();
	~OutsideUnit();
	OutsideUnit(const OutsideUnit&)            = delete;
	OutsideUnit& operator=(const OutsideUnit&) = delete;

private:
	DBcore* db_ = nullptr;
};

} // namespace hs::db
