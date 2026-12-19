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

// The content feed (docs/server/content-feed.md): game data from the content database, sent to Hailstone clients
// while they play. This file is the server's half of that contract: it builds each fed row from its source table,
// validates the rows, keeps the journal that gives every row a version (hs_content_feed, hs_content_meta), and
// answers a client's request with pieces of a transfer. World owns the one Feed; nothing here knows world or zone.
//
// A row's hash is 64-bit FNV-1a over its payload bytes (Hash below). The journal keeps hashes, not payloads: the
// payloads are built again from the source tables at every apply.

#include "common/hailstone_protocol.h"
#include "common/types.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Database;

namespace hs::content {

struct ApplyContext; // common/content_domains.h
struct ApplyOutput;  // common/content_apply.h

constexpr size_t kMaxKeyLength    = 64;  // hs_content_feed.row_key
constexpr int    kSpellLineFields = 237; // a RoF2 spells_us.txt line
constexpr int    kBaseDataFields  = 10;  // a BaseData.txt line
constexpr int    kMaxLevel        = 100; // base data and skill cap levels the client keeps
constexpr int    kMaxClass        = 16;
constexpr int    kMaxSkill        = 77;  // EQ::skills::HIGHEST_SKILL, the last skill a RoF2 client knows
constexpr size_t kKeptDeltas      = 8;   // built transfers kept beside the current full one

// What one connection may ask for. The contract lets a client have 32 pieces outstanding; the server cannot see
// what is outstanding, so it meters instead: a request costs the pieces it asks for, a connection may spend
// kGateBurstPieces at once and earns kGatePiecesPerSecond back. A request it cannot pay for yet waits its turn.
constexpr uint32 kGateBurstPieces     = 32;
constexpr uint32 kGatePiecesPerSecond = 64; // 2 MiB a second
constexpr size_t kGateWaiting         = 32; // requests kept waiting per connection; more are dropped
// Delta transfers world builds for requests (all connections together): a burst, then so many a second. A request
// that would need one more is told to restart.
constexpr uint32 kBuildBurst     = 16;
constexpr uint32 kBuildPerSecond = 4;

// The content domains: one table for every step 4 design (docs/server/step4-plan.md section 1 is the list of
// record, docs/server/databases.md shows it). Domains 1 to 15 are fed to clients; 16 to 31 are the server's own:
// journaled and versioned like the others, never put in a transfer body. The fed numbers are the wire's
// (HAILSTONE_CONTENT_DOMAIN_* in common/hailstone_protocol.h).
constexpr uint8 kDomainStrings       = HAILSTONE_CONTENT_DOMAIN_STRINGS;        // 1 db_str
constexpr uint8 kDomainSpells        = HAILSTONE_CONTENT_DOMAIN_SPELLS;         // 2 spells_new
constexpr uint8 kDomainBaseData      = HAILSTONE_CONTENT_DOMAIN_BASE_DATA;      // 3 base_data
constexpr uint8 kDomainSkillCaps     = HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS;     // 4 skill_caps
constexpr uint8 kDomainZones         = HAILSTONE_CONTENT_DOMAIN_ZONES;          // 5 zone
constexpr uint8 kDomainPolicy        = HAILSTONE_CONTENT_DOMAIN_POLICY;         // 6 hs_client_policy, client form
constexpr uint8 kDomainKitCategories = HAILSTONE_CONTENT_DOMAIN_KIT_CATEGORIES; // 7 hs_fellowship_kit_categories
// 8-15 free for fed domains
constexpr uint8 kFirstServerDomain   = 16;
constexpr uint8 kDomainItems         = 16; // items
constexpr uint8 kDomainSpellServer   = 17; // damageshieldtypes (the spell data clients do not get)
constexpr uint8 kDomainAaAbility     = 18; // aa_ability
constexpr uint8 kDomainAaRank        = 19; // aa_ranks
constexpr uint8 kDomainAaRankEffect  = 20; // aa_rank_effects
constexpr uint8 kDomainAaRankPrereq  = 21; // aa_rank_prereqs
constexpr uint8 kDomainQuests        = 22; // quest data drafts (canonical JSON)
constexpr uint8 kDomainKits          = 23; // hs_fellowship_kits
constexpr uint8 kDomainPolicyServer  = 24; // hs_client_policy, server keys
// 25-31 free for server-only domains
constexpr uint8 kLastDomain          = 31; // DomainBit() is 32 bits wide

// Whether a domain is the server's own: never in a transfer body, never marked resend.
constexpr bool ServerOnly(uint8 domain) { return domain >= kFirstServerDomain; }

// Whether a domain is in the table above (a number with a name and an owner).
constexpr bool KnownDomain(uint8 domain)
{
	return (domain >= kDomainStrings && domain <= kDomainKitCategories) ||
		(domain >= kDomainItems && domain <= kDomainPolicyServer);
}

// One row as built from its source table. A fed row carries its payload; a hashed row (server-only domains whose
// hash the database computes, content-registry.md 5.2) carries only its hash, and Plan, Restore and Validate never
// look at its payload.
struct Row {
	uint8       domain = 0; // kDomain* above
	std::string key;
	std::string payload;
	bool        hashed = false; // hash is given; payload is empty
	uint64      hash   = 0;
};
using Rows = std::vector<Row>;

uint64 Hash(std::string_view payload);
// A row's hash: the given one for a hashed row, Hash(payload) otherwise.
uint64 RowHash(const Row& row);
// A hashed row (no payload).
Row HashedRow(uint8 domain, std::string key, uint64 hash);
// A random set id, never 0: the set of a first apply.
uint64 NewSetId();

// A domain's bit in a changed-domain mask.
constexpr uint32 DomainBit(uint8 domain) { return 1u << domain; }
const char* DomainName(uint8 domain);

// The bit of every known domain: what a zone assumes changed when the version moved without names.
constexpr uint32 EveryDomainMask()
{
	uint32 mask = 0;
	for (uint8 d = 1; d <= kLastDomain; ++d) {
		if (KnownDomain(d)) {
			mask |= DomainBit(d);
		}
	}
	return mask;
}
constexpr uint32 kEveryDomain = EveryDomainMask();
// The bits of the domains clients get.
constexpr uint32 kFedDomains  = kEveryDomain & ((1u << kFirstServerDomain) - 1);

// Row builders. They format; Validate() below judges.
Row StringRow(int64 type, int64 id, std::string_view text);
Row SpellRow(int64 id, std::string_view line);
Row BaseDataRow(int64 level, int64 class_id, std::string_view line);
Row ZoneRow(int64 zone_id, std::string_view short_name, std::string_view long_name, int64 expansion);

// A spells_us.txt (or BaseData.txt) line from a row's column values, in column order; a NULL column is an empty
// field. MySQL's CONCAT_WS, which the exporter used, drops a NULL instead and shifts every later field.
std::string FileLine(const std::vector<const char*>& fields);

// skill_caps rows become one fed row per class and skill: u16 count, then the cap for each level 0 to count - 1 (a
// level the table lacks has cap 0). A level above kMaxLevel is left out, as the client leaves it out of
// SkillCaps.txt. False with a reason for a cell the payload cannot hold (a negative level, a cap outside u16) or a
// class or skill that cannot be a key.
struct SkillCap {
	int64 class_id = 0;
	int64 skill_id = 0;
	int64 level    = 0;
	int64 cap      = 0;
};
bool SkillCapRows(const std::vector<SkillCap>& caps, Rows& out, std::string& error);

// The checks of docs/server/content-feed.md "Applying a change". False with the first failure in error. A known
// domain without checks here (6, 7, 16-24) gets the key and payload limits only: its DomainHandler's validate
// (common/content_domains.h) judges the rest. An unknown domain is refused.
bool Validate(const Row& row, std::string& error);
bool Validate(const Rows& rows, std::string& error);

// A row as the feed holds it. A tombstone (deleted) has no payload. The map's order is the order of a transfer
// body: by domain, then by key.
struct Stored {
	uint32      version = 0; // the content version at which the row last changed
	uint64      hash    = 0;
	bool        deleted = false;
	bool        resend  = false; // journal only: left out of a served state once (Restore), see Plan
	std::string payload;
};
using RowKey = std::pair<uint8, std::string>;
using Store  = std::map<RowKey, Stored>;

struct State {
	uint64 set_id  = 0; // 0 = nothing was ever applied
	uint32 version = 0;
	Store  rows;
};

// What one apply changed.
struct Changes {
	std::vector<RowKey> keys;         // every row that got the new version, tombstones included
	uint32              domains  = 0; // DomainBit() of each changed domain
	size_t              added    = 0;
	size_t              changed  = 0;
	size_t              removed  = 0;
	bool                fresh    = false; // the first apply of a set: whatever the journal table holds is dropped
	std::vector<uint32> SpellIds() const;
	// The numeric keys of one domain's changed rows (spells, items, ...), tombstones included.
	std::vector<uint32> Ids(uint8 domain) const;
};

// The delta rule. `journal` is what was applied before (its payloads are not read), `source` the rows as the
// tables hold them now. On success `next` is the state to store: a changed or new row carries journal.version + 1,
// a row the source lacks becomes a tombstone at that version, everything else keeps its version, and the version
// goes up only when something changed. The first apply (journal.set_id 0) starts at version 1 with new_set_id.
// A journal row marked resend gets the new version even when its hash is the same: a client may hold the journal's
// version without that row.
// With force_bump, a journal with no differences still moves to version + 1, with no changed rows and an empty
// domain mask (every hs-control publish is one version; quest data's reconcile, quest-data.md 5.3).
// False, with next and changes untouched, when the source fails validation.
bool Plan(
	const State&  journal,
	const Rows&   source,
	uint64        new_set_id,
	State&        next,
	Changes&      changes,
	std::string&  error,
	bool          force_bump = false
);

// What can be served of an applied journal when the source cannot be applied now (it fails validation): the
// tombstones, and each row whose source payload still has the journal's hash. A row edited since is left out
// until a later apply succeeds, and so is a row the journal marks resend (left out before). `withheld` gets the
// key of every live journal row that is left out. A client that takes this state holds the journal's version
// without those rows, so the fed ones must be marked resend in the journal before the state is served
// (Feed::Apply, ResendKeys). Server-only rows follow the same rule (served when unchanged, withheld when changed)
// but are never marked: no client holds them, and the next apply versions a changed one anyway.
State Restore(const State& journal, const Rows& source, std::vector<RowKey>* withheld = nullptr);

// Of the keys Restore withheld, those to mark resend: fed rows the journal does not mark already.
std::vector<RowKey> ResendKeys(const State& journal, const std::vector<RowKey>& withheld);

// The inflated transfer body from version `from` to state.version: every fed row whose version is greater than
// from, sorted by domain. A full body (from 0) carries no tombstones. Server-only rows are never in it: a version
// that changed only those gives an empty delta.
std::string BuildBody(const State& state, uint32 from);

// A transfer: a body, deflated (zlib), cut into pieces by the reader of a request.
struct Transfer {
	uint32      from     = 0;
	uint32      to       = 0;
	uint32      raw_size = 0;
	std::string data;
	uint32      Pieces() const;
};

// The transfer from `from` to state.version: BuildBody, then deflated. Null, with a reason, when the body is larger
// than one transfer or cannot be compressed. Touches nothing but its arguments (RunApply builds the full transfer on
// the apply worker with it).
std::shared_ptr<const Transfer> BuildTransfer(const State& state, uint32 from, std::string* error = nullptr);

// The statements of the journal's write for one version (Feed::WriteJournalBody runs them, in order): the journal
// rows of every changed key (after a DELETE of the old set's rows when changes.fresh), then hs_content_meta. No
// transaction statement: the caller owns the transaction. `escape` quotes a key for SQL.
std::vector<std::string> JournalSql(
	const State&                                         next,
	const Changes&                                       changes,
	const std::function<std::string(const std::string&)>& escape
);

// One written version, for hs_content_versions (content-registry.md 5.3, slice R3c) and hs_content_meta.applied_by.
// kind: 1 apply, 2 boot apply, 3 undo, 4 rollback, 5 import, 6 hs-control publish (step4-plan.md).
struct VersionRecord {
	uint64      set_id   = 0;
	uint32      version  = 0;
	std::string applied_by;
	uint8       kind     = 1;
	uint32      rollback_to = 0; // kinds 3 and 4; 0: NULL
	std::string note;
	size_t      added    = 0;
	size_t      changed  = 0;
	size_t      removed  = 0;
	uint32      domains  = 0;
	size_t      warnings = 0;
};
// The statements that record it, in the journal's transaction: the hs_content_versions row (after a DELETE of the
// old set's rows when fresh: versions start again at 1 in a new set) and hs_content_meta.applied_by.
std::vector<std::string> VersionSql(
	const VersionRecord& v, bool fresh, const std::function<std::string(const std::string&)>& escape);
// hs_content_meta.registry_version and build_hash: the segments the version plays by (outside any transaction).
std::string RegistryNoteSql(uint64 set_id, uint32 registry_version, uint64 build_hash);

// A meter: `capacity` tokens at most, `per_second` earned back. Time is the caller's clock in milliseconds.
class Bucket {
public:
	Bucket(uint32 capacity, uint32 per_second);
	bool Take(uint32 cost, uint64 now_ms);

private:
	uint64 m_capacity; // thousandths of a token, as m_have
	uint64 m_per_second;
	uint64 m_have;
	uint64 m_last = 0;
};

// One connection's content requests, metered (kGate* above). World keeps one per world client, a zone one per
// zone client: a zone meters before it passes a request on to world.
class RequestGate {
public:
	enum class Verdict {
		Now,     // answer it
		Later,   // kept; Next() hands it back when the connection can pay for it
		Dropped, // too many are waiting already, or it is not a request and the connection cannot pay for it
	};
	Verdict Offer(std::string_view request, uint64 now_ms);

	// The oldest waiting request, once the connection can pay for it. Call until it returns false.
	bool Next(std::string& request, uint64 now_ms);
	bool Waiting() const { return !m_waiting.empty(); }

	// The pieces a request asks for, 1 to HAILSTONE_CONTENT_MAX_PIECES; 1 for anything that is not a request.
	static uint32 Cost(std::string_view request);

private:
	Bucket                  m_pieces{kGateBurstPieces, kGatePiecesPerSecond};
	std::deque<std::string> m_waiting;
};

struct ApplyResult {
	bool        ok      = false; // the source was read, validated and (if it differed) journaled
	bool        changed = false; // the version moved
	Changes     changes;
	bool        busy    = false; // refused before it ran (the publish lock, or an apply running)
	std::string message;         // one line for a log or a GM
};

class Feed {
public:
	// World's feed.
	static Feed& Instance();

	// Reads the source tables, validates, journals what changed and takes the result as the served state. When the
	// source fails validation or the journal cannot be written, nothing is applied: the feed keeps what it serves,
	// or at the first call serves what Restore() gives for the last applied version, after marking the rows that
	// leaves out in the journal (MarkResend). Adopt(RunApply(db, ...)) on the calling thread, without the publish
	// lock (world applies through its Applier).
	ApplyResult Apply(Database& db);

	// Takes what RunApply (common/content_apply.h) produced: the new state and its full transfer, or for a failure
	// before the feed served anything, the restored state. A check, a refused job, an adopt that found nothing new
	// and any other failure leave the served state alone. When the journal the apply read was not the served state
	// (another process journaled a version), the changes are measured from the served version (ChangesSince), so a
	// caller reloads every row in between. Main thread only.
	ApplyResult Adopt(ApplyOutput&& out);
	// Whether a state was taken since boot (ApplyInput::feed_loaded).
	bool Loaded() const { return m_loaded; }

	// Whether there is an applied version to serve.
	bool   Active() const { return m_state.set_id != 0 && m_state.version != 0; }
	uint64 SetId() const { return m_state.set_id; }
	uint32 Version() const { return m_state.version; }

	// Row counts per domain for #content status: live rows and tombstones.
	std::string Status() const;

	// Answers one OP_HailstoneContentRequest with the OP_HailstoneContent packets to send back, in order. Empty for
	// a request that is malformed, or when the feed is not active. now_ms is the caller's clock, for the meter on
	// delta builds (kBuild*).
	std::vector<std::string> Answer(std::string_view request, uint64 now_ms = 0);

	// A kind-2 packet for the current version.
	std::string Notice() const { return Header(HAILSTONE_CONTENT_KIND_NOTICE, m_state.set_id, 0, m_state.version); }

	// A body-less OP_HailstoneContent packet.
	static std::string Header(uint16 kind, uint64 set, uint32 from, uint32 to);
	// A kind-5 packet (reset): the header with `set` and `to`, then the u32 `tables` (HAILSTONE_CONTENT_RESET_*).
	static std::string Reset(uint64 set, uint32 to, uint32 tables);

	// Takes a state as the served one (after Plan or Restore; the unit tests call it directly). Kept transfers stay
	// only when the version went up within the same set: they are named by their versions alone.
	void SetState(State state);
	const State& GetState() const { return m_state; }

	// The transfer from `from` to `to`: built when `to` is the current version, otherwise only if still kept.
	std::shared_ptr<const Transfer> GetTransfer(uint32 from, uint32 to);
	// The same, but never built.
	std::shared_ptr<const Transfer> FindTransfer(uint32 from, uint32 to);
	// A kept transfer to `to` that a client holding version `have` can apply: the one with the greatest from at or
	// below have.
	std::shared_ptr<const Transfer> FindTransferFor(uint32 have, uint32 to);
	size_t KeptTransfers() const { return m_transfers.size(); }

	// Where the delta for a client holding version `have` starts: the greatest version at or below have that a
	// row of the current state carries, or 0. No row changed between the two, so the records are the same, and
	// clients at different versions share one transfer.
	uint32 DeltaBase(uint32 have) const;

	// The journal tables, in the content database.
	static bool EnsureTables(Database& db);
	static bool ReadJournal(Database& db, State& journal, std::string& error);
	// With ctx, each domain handler's write runs in the journal's transaction (common/content_domains.h).
	// WriteJournal is begin, WriteJournalBody, commit. WriteJournalBody runs inside a transaction the caller owns
	// (a nested START TRANSACTION would commit it): the caller rolls back when it returns false.
	static bool WriteJournal(
		Database& db, const State& next, const Changes& changes, std::string& error, ApplyContext* ctx = nullptr
	);
	static bool WriteJournalBody(
		Database& db, const State& next, const Changes& changes, std::string& error, ApplyContext* ctx = nullptr
	);
	// Marks journal rows resend (hs_content_feed.resend). A server-only key is skipped.
	static bool MarkResend(Database& db, const std::vector<RowKey>& keys, std::string& error);
	// Every domain's rows from the source tables: the built-in domains 1-5, then each registered DomainHandler's
	// read (common/content_domains.h).
	static bool ReadSource(Database& db, Rows& rows, std::string& error);

private:
	// Puts a transfer first in the cache and drops the oldest deltas beyond kKeptDeltas.
	void KeepTransfer(std::shared_ptr<const Transfer> t);

	State                                        m_state;
	bool                                         m_loaded = false; // a state was taken since boot
	std::vector<std::shared_ptr<const Transfer>> m_transfers;      // most recently used first
	std::vector<uint32>                          m_versions;       // the versions m_state's rows carry, ascending
	Bucket                                       m_builds{kBuildBurst, kBuildPerSecond};
};

} // namespace hs::content
