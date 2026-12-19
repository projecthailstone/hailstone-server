#pragma once

// Quest data's content domain 22 (docs/server/quest-data.md section 5, slice Q5): the DomainHandler that makes
// the quest drafts part of every apply. One quest is one hashed row (its name, FNV-1a of its canonical JSON); its
// payload never travels (server-only domain). The handler:
//   read      the six draft tables -> one hashed row per quest. Fails only on a database error: a quest whose
//             rows make no document gets a row anyway, and validate refuses it.
//   drift     reads hs_quest_published and compiles the drafts: when the published table differs from what an
//             apply of the drafts would leave (a row missing, tombstoned, of another JSON, a body that is not its
//             hash or not what the compiler makes, a live row no draft has), the apply makes a new version even
//             when the journal does not move, and its write repairs the table.
//   validate  compiles every quest (common/quest_data_compile.h) and checks its references against the content
//             tables in the apply's snapshot (what they are after this apply). Any error refuses the whole apply.
//   write     in the journal's transaction: reconciles hs_quest_published with the planned rows, not only the
//             changed ones (5.3 step 4).
//   moved     whether hs_quest_published has rows above a version: an adopted version's mask gets bit 22 when a
//             drift repair (no journal row) moved the table.
//   status    the published count and the drift against the journal, for #content status: without the bodies
//             (it runs on world's main loop), so a hand-edited body is found by the next apply's drift, not here.
//   history   a quest's history row is its canonical JSON (Hash of it is the journal's hash), from what the read gave.
//   restore   undo and rollback (content-registry.md 11): the draft written back from its history JSON, or removed
//             when the quest did not exist at the target. The apply that follows compiles and checks it like any
//             edit, so a quest that is invalid now (an item it gives was deleted since) refuses the rollback.
//   keep      a selective apply keeps an unselected quest at its applied JSON.
// read, drift, validate and write run one after the other on the thread of one RunApply (world's apply worker, the
// boot, hs-control's publish); what read and the compiler produced is kept between them in a thread-local scratch,
// checked by hash before it is used, so a stale one is never written.
//
// Zones read only hs_quest_published (slice Q6), never the drafts.

#include "common/content_feed.h"
#include "common/quest_data_compile.h"
#include "common/types.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class Database;

namespace hs::quests::data {

class RefLookup; // common/quest_data_refs.h

constexpr const char* kPublishedTable = "hs_quest_published";
constexpr size_t      kMaxHooksText   = 1024; // hs_quest_published.hooks

// One row of hs_quest_published.
struct Published {
	uint32      version   = 0;     // the content version at which this row last changed
	uint64      json_hash = 0;     // FNV-1a of the canonical JSON: the journal's hash for this key
	uint64      hash      = 0;     // FNV-1a of body: the zone checks it before loading
	bool        deleted   = false; // tombstone: no draft of that name
	bool        has_say   = false;
	bool        has_trade = false;
	std::string hooks;             // comma-separated
	std::string body;              // the compiled form; empty for a tombstone
};
using PublishedMap = std::map<std::string, Published>;

// What hs_quest_published should hold for each name: the live quests (JSON hash and, when known, the compiled
// body's hash and the flags and hooks the compiler gave; body_hash 0: none of them known); names absent here should
// be absent or tombstones.
struct Expected {
	uint64      json_hash = 0;
	uint64      body_hash = 0;
	bool        has_say   = false;
	bool        has_trade = false;
	std::string hooks;
};
using ExpectedMap = std::map<std::string, Expected>;

// What the handler reads and writes. The real one is SQL on the apply's connection; the unit tests put one in
// memory (SetPublishStoreFactory).
class PublishStore {
public:
	virtual ~PublishStore() = default;
	// Every draft as canonical JSON by name; `broken` the quests whose rows make no document, with why. False only
	// for a database error.
	virtual bool ReadDrafts(
		std::map<std::string, std::string>& drafts, std::map<std::string, std::string>& broken, std::string& error
	) = 0;
	// The published table; bodies only with with_body.
	virtual bool ReadPublished(PublishedMap& out, bool with_body, std::string& error) = 0;
	// Inserts or replaces these rows, in the caller's transaction.
	virtual bool WritePublished(const std::vector<std::pair<std::string, Published>>& rows, std::string& error) = 0;
	// Whether any row (tombstones included) was written at a version above `since`.
	virtual bool WrittenSince(uint32 since, bool& any, std::string& error) = 0;
	// The journal's live domain-22 rows (hs_content_feed), as ExpectedOf gives them: what #content status checks the
	// published table against. Not the served state: a refused boot serves the last version without the quests it
	// withheld, while the next apply plans from the journal, which still holds them.
	virtual bool ReadJournal(ExpectedMap& out, std::string& error) = 0;
	// Reference lookups in the same snapshot.
	virtual RefLookup& Refs() = 0;
	// History and undo (quest-data.md 5.5, slice Q7), in the caller's transaction: one draft's canonical JSON (found
	// false, and the call true, when there is no such quest); a draft written back from its JSON (its rows replaced,
	// updated_by "restore"); a draft removed (nothing to remove is not an error).
	virtual bool GetDraft(const std::string& name, std::string& json, bool& found, std::string& error) = 0;
	virtual bool WriteDraft(const std::string& json, std::string& error) = 0;
	virtual bool DeleteDraft(const std::string& name, std::string& error) = 0;
};
using PublishStoreFactory = std::function<std::unique_ptr<PublishStore>(Database&)>;

std::unique_ptr<PublishStore> MakeSqlPublishStore(Database& db);
// Tests only: the store every hook uses from now on; an empty function puts the SQL one back.
void SetPublishStoreFactory(PublishStoreFactory factory);

// hs_quest_published, when missing. DDL commits: outside any transaction, before the first apply.
bool EnsurePublishedTable(Database& db, std::string& error);
// The draft tables (quest_data_store.h) and hs_quest_published.
bool EnsureQuestDataTables(Database& db, std::string& error);

// Registers the domain-22 handler. Call once at startup, before the first apply, in every process that applies
// (world, hs-control's publish): a process without it would journal every quest as removed.
bool RegisterQuestDataDomain(std::string* error = nullptr);

// --- the pure parts, for the tests ---

// The hashed row of a quest whose draft rows make no document: a hash no JSON has, so Plan sees a change and
// validate refuses it.
hs::content::Row BrokenRow(const std::string& name, const std::string& why);

// The live domain-22 rows of a state (a journal, a plan).
ExpectedMap ExpectedOf(const hs::content::State& state);
// The domain-22 rows of an apply's source.
ExpectedMap ExpectedOf(const hs::content::Rows& source);

struct Drift {
	std::vector<std::string> missing; // a live quest with no published row, or only a tombstone
	std::vector<std::string> differ;  // another JSON, a body that is not its hash or not the compiled one
	std::vector<std::string> stale;   // a live published row of no live quest
	size_t Count() const { return missing.size() + differ.size() + stale.size(); }
	// "2 missing (a, b), 1 differing (c)", at most `shown` names each
	std::string Text(size_t shown = 5) const;
};
// With check_bodies, `published` must hold the bodies (ReadPublished with_body): each is checked against its hash.
// Where the compile is known (body_hash), the body hash, flags and hooks must be the compiler's too.
Drift FindDrift(const ExpectedMap& expected, const PublishedMap& published, bool check_bodies = true);

// The rows a write puts in hs_quest_published (5.3 step 4): every planned live quest whose published row is
// missing or differs (all of them on a fresh set), every quest this version changed, and a tombstone for every
// live published row the plan does not hold live. compiled holds each live quest's compile (json hash, result);
// one missing or of another hash fails with why.
struct PublishPlan {
	std::vector<std::pair<std::string, Published>> rows;
	size_t                                         upserts    = 0;
	size_t                                         tombstones = 0;
	size_t                                         repaired   = 0; // of them, rows the journal did not change
};
bool PlanPublished(
	const hs::content::State&                                    next,
	const hs::content::Changes&                                  changes,
	const PublishedMap&                                          published,
	const std::map<std::string, std::pair<uint64, CompileResult>>& compiled,
	PublishPlan&                                                 plan,
	std::string&                                                 error
);

// "; 3 quests changed" (or the repair) for an apply's answer; "" when domain 22 did not move.
std::string ApplySummary(const hs::content::Changes& changes);

} // namespace hs::quests::data
