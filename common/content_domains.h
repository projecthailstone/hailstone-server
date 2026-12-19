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

// Content domain handlers (docs/server/hailstone-native.md "Domain handlers", quest-data.md 5.2): how a domain
// beyond the feed's built-in five (strings, spells, base data, skill caps, zones) takes part in an apply without
// editing the feed. A handler is registered once at startup, before the first apply, by the process that applies
// (world today; hs-control's publish later). Each hook may be null.
//
// An apply runs: read (Feed::ReadSource), Plan, validate (errors refuse the apply, nothing is written), write (in
// the journal's transaction, only when the journal is written), and the zones' hooks once world names the changed
// domains (DomainHooks below). restore is the undo of one row (content-registry.md R6); status adds a line to
// #content status.
//
// Threads: in world, read, validate and write run on the apply worker (common/content_apply.h, Applier), not on the
// main loop, while the main loop serves logins and may run status. Those three hooks use only ctx.db (or the db they
// are given, the worker's own connection) and what the context holds: no world singleton (ZoneStore, SkillCaps,
// rules, the zone list, Lua), no cache of their own without a lock, no GM say. They may log: on the worker a log line
// goes to the console and the log file only (EQEmuLogSys::MarkWorkerThread). World's own copies of a changed domain
// are reloaded by WorldContentFeed on the main loop after the apply, from the domain mask, and a zone's in its
// DomainHooks. status runs on the main loop (content_db). Registration is boot-only: world freezes the registry
// (FreezeDomainHandlers) before the worker starts, and a later Register or Unregister is refused.
//
// Also here, for zones: DomainHooks, the callbacks a zone runs for each changed domain.

#include "common/content_feed.h"
#include "common/types.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

class Database;

namespace hs::content {

constexpr size_t kMaxApplyErrorLines = 50; // error lines an apply answers with; the rest are counted
// Bytes of error text an apply answers with. The GM's reply is cut at 4096 bytes (Client::Message), and the
// sentence around the errors ("Content not applied: ... The content feed is off") must still fit after them.
constexpr size_t kMaxApplyErrorBytes = 3000;

// One apply or publish; lives until it commits or fails.
struct ApplyContext {
	Database&                db;      // the applier's connection
	const State&             journal; // what is applied now
	const State&             next;    // after Plan
	const Changes&           changes;
	uint32                   version; // the version being written (next.version)
	std::vector<std::string> errors;  // a validate that adds one refuses the apply
	std::vector<std::string> warnings;
};

struct DomainHandler {
	uint8 domain = 0;
	// read, validate and write run on world's apply worker: see "Threads" above.
	// Reading only: the domain's source -> rows (appended). False only for a database error: a failed read at boot
	// switches the client feed off, so content problems belong in validate.
	bool (*read)(Database& db, Rows& rows, std::string& error) = nullptr;
	// Read phase, after every domain's read (same snapshot, same thread): whether the domain's own written state
	// (quest data's hs_quest_published) differs from what an apply of `source` would leave, so the apply must make a
	// new version even when the journal does not differ (Plan's force_bump), with this domain's bit in its mask:
	// the write then repairs it. False only for a database error. Not called for adopt.
	bool (*drift)(Database& db, const Rows& source, bool& differs, std::string& error) = nullptr;
	// Whether the domain's own written state has rows written at a version above `since` (quest data: rows of
	// hs_quest_published), for a version world serves but did not write itself (an adopt, or an apply that catches
	// up with a version hs-control journaled): a drift repair moves no journal row, so the mask of such a version
	// gets this domain's bit only from here. False for a database error (the bit is then set anyway).
	bool (*moved)(Database& db, uint32 since, bool& moved, std::string& error) = nullptr;
	// After Plan, before anything is written.
	void (*validate)(ApplyContext& ctx) = nullptr;
	// In the journal's transaction, after the journal rows. False rolls the whole apply back.
	bool (*write)(ApplyContext& ctx, std::string& error) = nullptr;
	// Undo: put one source row back as it was (row_data), or remove it (null). Runs in the rollback's transaction, on
	// the worker. A journaled domain without it makes undo and rollback refuse (content-registry.md 11).
	bool (*restore)(Database& db, const std::string& key, const std::string* row_data, std::string& error) = nullptr;
	// A line or more for #content status.
	void (*status)(Database& db, const State& journal, std::string& out) = nullptr;

	// History (content-registry.md 11, slice R6; common/content_history.h). All run on the apply's thread.
	// history: the source rows of these keys as history keeps them (row_data JSON by key, in the apply's transaction);
	// a key left out has no source row. It may answer for a key the next state deletes (the policy table, whose
	// rendered rows can be empty while the table is not): the delete entry then keeps it. Without it the domain keeps
	// no history, and undo and rollback refuse when its rows changed.
	bool (*history)(Database& db, const std::vector<std::string>& keys, std::map<std::string, std::string>& out,
		std::string& error) = nullptr;
	// The row payload an apply plans with, from a history row_data: Hash(payload) is the journal's hash. Null: the
	// domain's rows are hashed rows whose hash is Hash(row_data) (quest data's canonical JSON).
	bool (*payload)(const std::string& row_data, std::string& payload, std::string& error) = nullptr;
	// A selective apply keeps this key at the journal's version while the table holds an edit of it: the row as history
	// holds it, for the handler's own validate and write (quest data compiles and publishes that draft, not the
	// table's). Called after read, before drift.
	void (*keep)(const std::string& key, const std::string& row_data) = nullptr;
	// Another domain built from the same source (the policy table: 6 and 24). A rollback gives this domain's restore
	// the newest history entry of either at or below the target (both restores rewrite the shared source).
	uint8 group = 0;
};

// Registers (or replaces) the handler of a domain. Refused, with a reason: a domain not in the table
// (KnownDomain), a read for a built-in domain (1-5), which Feed::ReadSource reads itself, and any registration
// once the registry is frozen. Call at startup, on the main thread, before the first apply.
bool RegisterDomainHandler(const DomainHandler& handler, std::string* error = nullptr);
// Does nothing once the registry is frozen.
void UnregisterDomainHandler(uint8 domain);
// From now on the registry is read from the apply worker: Register and Unregister are refused. World calls it in
// WorldContentFeed::Start, before the worker starts; false thaws it (the unit tests).
void FreezeDomainHandlers(bool frozen = true);
bool DomainHandlersFrozen();
const DomainHandler* FindDomainHandler(uint8 domain);
// Every registered handler, by domain.
std::vector<DomainHandler> DomainHandlers();

// Each handler's read, in domain order, appended to rows. A row of another domain than its handler's is an error.
bool ReadHandlerRows(Database& db, Rows& rows, std::string& error);

// Each handler's drift, in domain order: `domains` gets the DomainBit of each domain whose written state differs.
bool HandlerDrift(Database& db, const Rows& source, uint32& domains, std::string& error);

// Each handler's moved, in domain order: the DomainBit of each domain with written state above `since`. A handler
// that cannot tell (a database error, logged) counts as moved: zones reload what did not change, never the reverse.
uint32 HandlerMovedSince(Database& db, uint32 since);

// Each handler's validate, in domain order. True when no handler added an error.
bool ValidateHandlers(ApplyContext& ctx);

// The errors as one text: the first errors joined by "; ", at most kMaxApplyErrorLines of them and
// kMaxApplyErrorBytes in all, then how many more there are (each one is in the world log). A first error longer
// than the limit is cut and ends in "...".
std::string ErrorText(const std::vector<std::string>& errors);

// Each handler's write, in domain order; stops at the first that fails.
bool WriteHandlers(ApplyContext& ctx, std::string& error);

// The restore of one row of a domain. False when the domain has no restore hook, or the hook fails.
bool RestoreRow(Database& db, uint8 domain, const std::string& key, const std::string* row_data, std::string& error);

// Each handler's status, appended to out.
void HandlerStatus(Database& db, const State& journal, std::string& out);

// The apply's checks: Plan, then the handlers' validate. On success next and changes are what to journal and
// warnings what the handlers warned about; on failure they are untouched and error says why.
bool CheckApply(
	Database&                 db,
	const State&              journal,
	const Rows&               source,
	uint64                    new_set_id,
	State&                    next,
	Changes&                  changes,
	std::vector<std::string>& warnings,
	std::string&              error
);

// A zone's callbacks per domain (hs::content::zone::OnDomainChanged): run after the zone took a version that
// changed the domain. Run calls the hooks of every domain in the mask, in domain order, each domain's in the
// order they were added, and returns how many it called.
class DomainHooks {
public:
	void   Add(uint8 domain, std::function<void()> hook);
	size_t Run(uint32 domains) const;
	size_t Count() const;

private:
	std::vector<std::pair<uint8, std::function<void()>>> m_hooks;
};

} // namespace hs::content
