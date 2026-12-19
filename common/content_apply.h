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

// The apply, split (docs/server/content-registry.md 8.1, slice R3a). RunApply reads all content, plans, validates
// and journals; it touches no Feed member, so it runs on any thread with its own connection: world's Applier (one
// worker thread), world's boot (inline), hs-control's publish (in hs-control's own transaction). Its ApplyOutput
// goes to Feed::Adopt on world's main thread, which takes the new state.
//
// Kinds: apply (a GM, the console), check (writes nothing), boot, publish (hs-control: in the caller's transaction,
// which the caller commits), adopt (a journal another process wrote: read and Restore, never Plan), undo and rollback
// (slice R6: the rows of every key changed after the target written back from history, then the apply, all in one
// transaction). Import-apply stays refused: content:import (slice R8, common/content_export.h) writes the tables and
// the admin applies, so validation still decides.
//
// History (slice R6, common/content_history.h): every kind that writes a version writes the history of the keys it
// changed in the journal's transaction (the first such version also the baseline of every other key), and prunes
// what Content:HistoryDays no longer keeps.

#include "common/content_build.h"
#include "common/content_feed.h"
#include "common/content_history.h"
#include "common/content_registry.h"
#include "common/content_validate.h"
#include "common/types.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class Database;

namespace hs::content {

struct ApplyContext; // common/content_domains.h

// The lock every content writer takes (step4-plan.md "Locks"): world's Applier, hs-control's publish,
// quest-data:put, policy:import, content:import. A MariaDB lock belongs to a connection.
constexpr const char* kPublishLock         = "hs_content_publish";
constexpr uint32      kBootLockSeconds     = 60; // the boot apply waits this long; a GM or the console does not wait
constexpr const char* kBeingPublished      = "content is being published, try again in a few seconds";
constexpr const char* kApplyRunning        = "an apply is running, try again when it has finished";

enum class ApplyKind : uint8 {
	Apply       = 1,
	Check       = 2,
	CheckAll    = 3, // Check, and every unchanged row against the strict rules (as warnings)
	Boot        = 4,
	Undo        = 5, // R6
	Rollback    = 6, // R6
	ImportApply = 7, // R8
	Publish     = 8, // hs-control, in the caller's transaction
	Adopt       = 9, // a journal written elsewhere
};
const char* ApplyKindName(ApplyKind kind);

// Whether the kind writes rows back from history before it applies (one transaction from the first read).
constexpr bool RollsBack(ApplyKind k)
{
	return k == ApplyKind::Undo || k == ApplyKind::Rollback;
}

// Whether the kind takes the publish lock (in the Applier) and counts as "an apply" for one-at-a-time. Adopt only
// reads and marks; publish runs under hs-control's own lock.
constexpr bool TakesPublishLock(ApplyKind k)
{
	return k != ApplyKind::Adopt && k != ApplyKind::Publish;
}
// Whether the kind calls the audit sink (inside the journal transaction, when it writes a version).
constexpr bool Audited(ApplyKind k)
{
	return k == ApplyKind::Apply || k == ApplyKind::Boot || k == ApplyKind::Undo || k == ApplyKind::Rollback ||
		k == ApplyKind::ImportApply;
}

// Who asked for an apply, for its audit row (management.md "The audit log"). Empty `source`: the sink derives it
// (system for the boot apply, world otherwise, named by `who`). hs-control's content.apply sets it to the admin's.
struct AuditActor {
	std::string           source;   // web, cli, cli-local, ingame, world, system
	std::optional<uint32> admin_id; // hs-control's admin id, or the GM's game account id
	std::string           name;     // the admin, or the GM's account and character
	std::string           role;     // the admin's role, or the GM's status
	std::string           request_id;
};

// What one written version is, for the audit sink (management.md's hs_audit writes the content.* row from it).
struct AppliedVersion {
	ApplyKind           kind         = ApplyKind::Apply;
	std::string         who;          // the GM's name, "console", "boot", or a tool's name
	std::string         note;
	AuditActor          actor;
	uint64              set_id       = 0;
	uint32              version      = 0; // the version written
	uint32              from_version = 0; // the journal's version before it (0: the first apply of a set)
	size_t              added        = 0;
	size_t              changed      = 0;
	size_t              removed      = 0;
	uint32              domains      = 0;
	std::vector<RowKey> keys;
};

// The audit hook (content-registry.md 8.1). Called by RunApply on the thread it runs on, inside the journal
// transaction, after the journal rows, for the Audited() kinds. A sink that returns false fails the apply: nothing is
// committed. Without a sink nothing is called; world logs the result line instead. Set at startup; an empty function
// removes it.
using AuditSink = std::function<bool(Database& db, const AppliedVersion& version, std::string& error)>;
void      SetAuditSink(AuditSink sink);
AuditSink GetAuditSink();

struct ApplyInput {
	ApplyKind   kind = ApplyKind::Apply;
	std::string who;
	std::string note;
	AuditActor  actor;                  // for the audit row (empty: derived from kind and who)
	uint32      target_version = 0;     // rollback (R6); undo takes the journal's version - 1
	bool        force_bump     = false; // a new version even when nothing differs (publish always bumps)
	uint32      lock_seconds   = 0;     // the Applier's wait for the publish lock (kBootLockSeconds at boot)
	// What the main thread serves at the time of the request.
	bool        feed_loaded    = false; // Feed has taken a state since boot: if not, a failure serves Restore()
	uint64      served_set     = 0;
	uint32      served_version = 0;
	uint64      new_set_id     = 0;     // the set id of a first apply; 0 picks a random one
	// The registry's rules (slice R3b). Items are built under the rules world read at boot; their build hash names the
	// segments.
	ItemBuildRules rules;
	// The record the server serves for an item id (the container rule); empty: none.
	std::function<bool(uint32 id, EQ::ItemData& out)> served_item;
	// The registry's segments (slice R3c): the folder holding "current" and the set folders. Empty: no segments are
	// looked for or written (hs-control's publish, the unit tests that do not test them). Kinds apply, boot and adopt
	// use it.
	std::string registry_root;
	Pin         registry_served;                // the version world plays by (a delta's base when it is the last one)
	uint32      compact_percent      = 25;      // Content:RegistryCompactPercent
	uint32      segment_keep_minutes = 10;      // Content:SegmentKeepMinutes
	// Slice R6. Selective apply (kinds apply, check and publish): only these keys move; every other key keeps the
	// journal's entry, and its edits stay unapplied. Empty: everything.
	Selection   only;
	uint32      history_days = 30;              // Content:HistoryDays (0: keep all history); a publish never prunes
	int64       now          = 0;               // seconds since the epoch, for retention (0: the clock)
	// Slice R8 (Content:AutoExport): the Applier's After hook runs once the result is posted (world: the git export).
	bool        export_after = false;
	// Slice D5-2b (`world content:build-segments`, docs/server/hot-patch-ops.md 4.5 item 4): an adopt that only
	// builds (or reuses) this build's segments of the journal's version and writes current.<build>. Nothing else is
	// written: no resend marks, no hs_content_meta note (it records the running world's build), no legacy "current",
	// no pruning. For Adopt only; another kind refuses it.
	bool        segments_only = false;
};

// The kinds that keep the registry's segments: they write or pick the segments the version they serve plays by.
constexpr bool KeepsRegistry(ApplyKind k)
{
	return k == ApplyKind::Apply || k == ApplyKind::Boot || k == ApplyKind::Adopt || k == ApplyKind::Undo ||
		k == ApplyKind::Rollback;
}

// Which segments the served version plays by after a RunApply (content-registry.md 7.4 and 8.1, slice R3c).
struct RegistryOutcome {
	bool        kept       = false; // the kind keeps the registry and a root was given
	bool        ready      = false; // (set_id, version, build_hash) are published: play by them ("current" names them)
	bool        reused     = false; // published before this run (a restart with nothing changed)
	bool        built      = false; // written by this run
	bool        full       = false; // built without an older version: new bases of everything
	bool        stale      = false; // older than the content: rows changed since wait for an apply (withheld edits)
	uint64      set_id     = 0;
	uint32      version    = 0;     // the registry version: at or below the content version
	uint64      build_hash = 0;
	bool        items_base  = false; // a new items base at this version
	bool        spells_base = false;
	uint32      item_delta  = 0;     // records in the deltas
	uint32      spell_delta = 0;
	size_t      changed_items  = 0;
	size_t      changed_spells = 0;
	bool        aa_rebuilt     = false; // the AA file built from the rows (slice R5), not the older version's again
	size_t      pruned         = 0;  // old segment files removed
	std::string note;                // why not ready, or what the reuse or build was
};

struct ApplyOutput {
	ApplyKind                kind    = ApplyKind::Apply;
	bool                     ok      = false; // read, planned, validated, and (if it moved) journaled
	bool                     changed = false; // the version moved (adopt: the journal was ahead)
	bool                     busy    = false; // refused before it ran: the publish lock, or an apply running
	std::string              error;           // why not, when !ok (no "Content not applied" around it)
	std::string              message;         // one line for a log or a GM
	std::vector<std::string> problems;        // every validation error (error holds the first ones)
	std::vector<std::string> warnings;
	State                    next;            // ok: the state to serve (adopt: what Restore serves)
	Changes                  changes;
	size_t                   withheld = 0;    // adopt: journal rows left out because they were edited since
	// The fail path when the feed serves nothing yet (!feed_loaded): what Restore gives, the withheld fed rows
	// already marked resend. Unset when there was nothing to restore or the marks could not be written.
	std::optional<State>            restored;
	std::string                     restore_error;   // the marks could not be written
	// The journal as the read found it (set once it was read). Feed::Adopt measures the changes from what it
	// serves when that is not this journal (a version another process journaled and world never adopted).
	uint64                          journal_set     = 0;
	uint32                          journal_version = 0;
	size_t                          journal_rows    = 0;
	// Domains whose own written state (content_domains.h, moved) has rows above the served version, read when the
	// journal is ahead of what world serves (same set): Feed::Adopt adds them to the changes it measures from the
	// served version, since a drift repair hs-control journaled moved no journal row.
	uint32                          moved_domains   = 0;
	std::shared_ptr<const Transfer> full;            // BuildTransfer(next or restored, 0); null for check and publish
	AppliedVersion                  audit;           // the version written (ok and changed)
	Changes                         server_changes;  // what changed (an apply) or would change (a check) in 16 and 17
	RegistryOutcome                 registry;        // KeepsRegistry kinds
	size_t                          checked_rows = 0; // a check: item and spell rows the registry's rules judged
	// Slice R6.
	uint32                          rollback_to   = 0; // undo and rollback: the version put back
	size_t                          restored_rows = 0; // undo and rollback: keys written back from history
	size_t                          history_rows  = 0; // history entries this version wrote (baseline included)
	bool                            baseline      = false; // this version started the history (every key written)
	size_t                          history_pruned = 0;
	size_t                          held          = 0; // selective apply: edited keys left out (they stay unapplied)
	size_t                          rebuilt       = 0; // registry rows taken from history (boot, adopt, selective)
	// Slice D5-6b: refused because a deploy holds content publishes (hs_content_holds, hot-patch-ops.md 4.5): the hold's
	// message ("content publishes are held by deploy N ..."); also in error. Empty otherwise.
	std::string                     held_by;
};

// Slice D5-6b: whether moving the journal from `journal` to `next` (with `changes`) makes a new registry version, which
// a publish hold refuses (hot-patch-ops.md 4.5 point 6): a new set, or a changed key of a registry domain (items,
// spells, AAs, ...). A version that changes only other domains (client policy, quests' data, the Fellowship kits)
// reuses the registry's segments of the version before (PlanRegistry: "segments of version N reused"), so it exists
// for both layouts already and is not held.
bool MakesRegistryVersion(const State& journal, const State& next, const Changes& changes);

// Whether this RunApply wrote a version of an audited kind, so the audit sink (when one is set) wrote its row in
// that transaction. Read it before Feed::Adopt: Adopt also marks an apply changed when the feed only moves up to a
// journal another process wrote ("Content unchanged since the journal's version N"), and no row was written then.
inline bool WroteAuditedVersion(const ApplyOutput& out)
{
	return out.ok && out.changed && Audited(out.kind);
}

// What RunApply reads and writes. SqlApplyStore is the real one; the unit tests use one in memory.
class ApplyStore {
public:
	virtual ~ApplyStore() = default;

	virtual Database& Db() = 0; // for the domain handlers and the audit sink
	// DDL: commits implicitly, so never inside a transaction.
	virtual bool EnsureTables(std::string& error) = 0;
	// One consistent read-only snapshot for the whole read phase (5.1).
	virtual bool BeginRead(std::string& error) = 0;
	virtual void EndRead() = 0;
	virtual bool ReadJournal(State& journal, std::string& error) = 0;
	virtual bool ReadSource(Rows& rows, std::string& error) = 0;
	// The journal's transaction.
	virtual bool Begin(std::string& error) = 0;
	virtual bool Commit(std::string& error) = 0;
	virtual void Rollback() = 0;
	virtual bool WriteJournalBody(const State& next, const Changes& changes, std::string& error, ApplyContext* ctx) = 0;
	virtual bool MarkResend(const std::vector<RowKey>& keys, std::string& error) = 0;
	// The publish lock: 1 taken, 0 held by another connection after the wait, -1 an error.
	virtual int  Lock(uint32 timeout_seconds, std::string& error) = 0;
	virtual void Unlock() = 0;
	// Before a job on a connection that may have sat idle.
	virtual void Ping() {}

	// The registry's reads (slice R3b), inside the read snapshot. The defaults read nothing (a store without items).
	// Domains 16 and 17 as hashed rows, appended.
	virtual bool ReadServerRows(Rows& rows, std::string& error) { (void) rows; (void) error; return true; }
	// Every items id: 1 read, 0 this store has no items table (the reagent rule is not checked), -1 an error.
	virtual int  ReadItemIds(std::vector<uint32>& ids, std::string& error) { (void) ids; (void) error; return 0; }
	// The full rows of these items (sorted ids), each handed to `each` once.
	virtual bool ReadItems(
		const std::vector<uint32>& ids, const std::function<void(const ItemsRepository::Items&)>& each, std::string& error)
	{
		(void) ids; (void) each; (void) error;
		return true;
	}
	// The content rows that name any of these ids (items or spells, by domain): ReferenceSources(), and for spells
	// also the AA rank effects. Tables that do not exist are skipped.
	virtual bool ReadReferences(uint8 domain, const std::vector<uint32>& ids, std::vector<Reference>& out, std::string& error)
	{
		(void) domain; (void) ids; (void) out; (void) error;
		return true;
	}
	// The registry's builds (slice R3c), inside the read snapshot: every damageshieldtypes row, and the four AA
	// tables (a full build). The defaults read nothing.
	virtual bool ReadDamageShields(std::vector<std::pair<int32, uint8>>& out, std::string& error)
	{
		(void) out; (void) error;
		return true;
	}
	virtual bool ReadAa(AaData& out, std::string& error) { (void) out; (void) error; return true; }
	// The version's hs_content_versions row and hs_content_meta.applied_by, in the journal's transaction.
	virtual bool WriteVersionRecord(const VersionRecord& v, bool fresh, std::string& error)
	{
		(void) v; (void) fresh; (void) error;
		return true;
	}
	// hs_content_meta.registry_version and build_hash, after the journal (no transaction).
	virtual bool NoteRegistry(uint64 set, uint32 version, uint64 build, std::string& error)
	{
		(void) set; (void) version; (void) build; (void) error;
		return true;
	}
	// Whether the read snapshot (and the publish lock, when Lock took it) still belong to this session: false when
	// the connection was dropped and silently opened again since. Called at the end of the read phase.
	virtual bool SameSession(std::string& error) { (void) error; return true; }
	// Slice D5-6b: the publish holds (hs_content_holds) as one message, "" when none. Read in the read phase, under the
	// publish lock, by every kind that would make a new registry version (hot-patch-ops.md 4.5 point 6). The default
	// (a store in memory) holds nothing.
	virtual bool ReadHold(std::string& held_by, std::string& error)
	{
		(void) error;
		held_by.clear();
		return true;
	}

	// History (slice R6, common/content_history.h). The defaults are a store without history: nothing is written,
	// nothing found, so undo and rollback are refused and the registry is never rebuilt from history.
	virtual bool HistoryOn() { return false; }
	// hs_content_meta.history_from: the oldest version history can rebuild (0: none).
	virtual bool ReadHistoryFloor(uint32& floor, std::string& error)
	{
		(void) error;
		floor = 0;
		return true;
	}
	// The source rows of these keys of a built-in domain (1-5, 16-21) as history keeps them, in the current read or
	// transaction; domains 16 and 17 with their SQL hash. A key with no row is left out.
	virtual bool ReadSourceRows(
		uint8 domain, const std::vector<std::string>& keys, std::map<std::string, SourceRow>& out, std::string& error)
	{
		(void) domain; (void) keys; (void) out; (void) error;
		return true;
	}
	// In the journal's transaction: every entry dropped (a new set), entries added, the floor moved.
	virtual bool ClearHistory(std::string& error) { (void) error; return true; }
	virtual bool InsertHistory(const std::vector<HistoryEntry>& entries, std::string& error)
	{
		(void) entries; (void) error;
		return true;
	}
	virtual bool SetHistoryFloor(uint32 floor, std::string& error) { (void) floor; (void) error; return true; }
	// The newest entry of each key at or below version (live_only: the newest upsert), by key.
	virtual bool ReadHistoryAt(
		uint8 domain, const std::vector<std::string>& keys, uint32 version, bool live_only,
		std::map<std::string, HistoryEntry>& out, std::string& error)
	{
		(void) domain; (void) keys; (void) version; (void) live_only; (void) out; (void) error;
		return true;
	}
	// Writes one key of a built-in domain back (json null: removes it), in the rollback's transaction.
	virtual bool RestoreRow(uint8 domain, const std::string& key, const std::string* json, std::string& error)
	{
		(void) domain; (void) key; (void) json;
		error = "this store cannot write rows back";
		return false;
	}
	// Retention, in the journal's transaction: the cut (RetentionCut over hs_content_versions), the entries it lets go
	// (RetentionDeletes), and the floor moved up to the cut. floor and removed tell what was done.
	virtual bool PruneHistory(uint32 days, int64 now, uint32& floor, size_t& removed, std::string& error)
	{
		(void) days; (void) now; (void) floor; (void) error;
		removed = 0;
		return true;
	}
	// The versions at which one key changed, newest first (at most kKeyHistoryShown), with their version records.
	virtual bool ReadKeyHistory(uint8 domain, const std::string& key, std::vector<KeyHistoryLine>& out, std::string& error)
	{
		(void) domain; (void) key; (void) out; (void) error;
		return true;
	}
};

class SqlApplyStore : public ApplyStore {
public:
	explicit SqlApplyStore(Database& db) : m_db(db) {}

	Database& Db() override { return m_db; }
	bool EnsureTables(std::string& error) override;
	bool BeginRead(std::string& error) override;
	void EndRead() override;
	bool ReadJournal(State& journal, std::string& error) override;
	bool ReadSource(Rows& rows, std::string& error) override;
	bool Begin(std::string& error) override;
	bool Commit(std::string& error) override;
	void Rollback() override;
	bool WriteJournalBody(const State& next, const Changes& changes, std::string& error, ApplyContext* ctx) override;
	bool MarkResend(const std::vector<RowKey>& keys, std::string& error) override;
	int  Lock(uint32 timeout_seconds, std::string& error) override;
	void Unlock() override;
	void Ping() override;
	bool SameSession(std::string& error) override;
	bool ReadHold(std::string& held_by, std::string& error) override;
	bool ReadServerRows(Rows& rows, std::string& error) override;
	int  ReadItemIds(std::vector<uint32>& ids, std::string& error) override;
	bool ReadItems(
		const std::vector<uint32>& ids, const std::function<void(const ItemsRepository::Items&)>& each,
		std::string& error) override;
	bool ReadReferences(uint8 domain, const std::vector<uint32>& ids, std::vector<Reference>& out, std::string& error)
		override;
	bool ReadDamageShields(std::vector<std::pair<int32, uint8>>& out, std::string& error) override;
	bool ReadAa(AaData& out, std::string& error) override;
	bool WriteVersionRecord(const VersionRecord& v, bool fresh, std::string& error) override;
	bool NoteRegistry(uint64 set, uint32 version, uint64 build, std::string& error) override;
	bool HistoryOn() override { return true; }
	bool ReadHistoryFloor(uint32& floor, std::string& error) override;
	bool ReadSourceRows(
		uint8 domain, const std::vector<std::string>& keys, std::map<std::string, SourceRow>& out, std::string& error)
		override;
	bool ClearHistory(std::string& error) override;
	bool InsertHistory(const std::vector<HistoryEntry>& entries, std::string& error) override;
	bool SetHistoryFloor(uint32 floor, std::string& error) override;
	bool ReadHistoryAt(
		uint8 domain, const std::vector<std::string>& keys, uint32 version, bool live_only,
		std::map<std::string, HistoryEntry>& out, std::string& error) override;
	bool RestoreRow(uint8 domain, const std::string& key, const std::string* json, std::string& error) override;
	bool PruneHistory(uint32 days, int64 now, uint32& floor, size_t& removed, std::string& error) override;
	bool ReadKeyHistory(uint8 domain, const std::string& key, std::vector<KeyHistoryLine>& out, std::string& error)
		override;

private:
	// The session's CONNECTION_ID(): 0 when none was taken. A reconnect (DBcore reconnects without a word on the next
	// query after a lost connection) gives a new one, and loses the snapshot and the named lock with the old one.
	uint64 SessionId(std::string& error);
	bool   CheckSession(std::string& error);

	Database& m_db;
	uint64    m_session = 0;     // taken by Lock, or by BeginRead when no lock is held
	bool      m_locked  = false;
};

// The changes of serving `state` to whoever holds version `since` of its set (fresh: another set, or nothing; every
// live row then). Every row above `since`, tombstones included. An adopt's changes, and Feed::Adopt's for an apply
// whose journal was ahead of what world served.
Changes ChangesSince(const State& state, bool fresh, uint32 since);

// The apply (content-registry.md 8.1). Takes no lock: the Applier does, and hs-control's publish holds its own.
// Logs nothing of its own (it may run off the main thread); the caller logs the message and the problems.
ApplyOutput RunApply(ApplyStore& store, const ApplyInput& in);
ApplyOutput RunApply(Database& db, const ApplyInput& in);

// World's apply worker: one thread, one store (its own connection to the content database). Jobs run one at a
// time in order; their results are handed back on the thread that calls Poll (world's main loop). Before Start, or
// when the thread could not start, Post runs the job at once on the calling thread (the result still comes through
// Poll).
// What a finished job left served, for the work that follows it on the same thread and connection (slice R8: the
// content export after an apply or adopt, content-registry.md 8.1 and 12).
struct AfterApply {
	ApplyKind kind    = ApplyKind::Apply;
	uint64    set_id  = 0;
	uint32    version = 0;
};
// Set when the job asked for it (ApplyInput::export_after), succeeded, and serves a version: every kind but check and
// publish.
std::optional<AfterApply> AfterOf(const ApplyInput& in, const ApplyOutput& out);

class Applier {
public:
	using Done  = std::function<void(ApplyOutput&&)>;
	using After = std::function<void(ApplyStore& store, const AfterApply& after)>;

	explicit Applier(std::unique_ptr<ApplyStore> store);
	~Applier();

	void Start();
	void Stop(); // waits for the running job; queued ones are dropped

	// Runs one job on the calling thread, now (world's boot). Takes the publish lock for TakesPublishLock kinds,
	// waiting in.lock_seconds; refused (busy) when the lock is held or a job is running.
	ApplyOutput RunNow(const ApplyInput& in);

	// Queues a job. A TakesPublishLock kind posted while another is queued or running is answered at once (busy,
	// kApplyRunning), through Poll like any result.
	void Post(const ApplyInput& in, Done done);

	// Hands finished jobs to their Done, on this thread. Returns how many.
	size_t Poll();

	// Runs after each job AfterOf names, on the thread that ran it (the worker, or the boot's RunNow), with the job's
	// store, once its result is posted: the GM hears the apply before the export starts. Set before Start.
	void SetAfter(After after);

	// A TakesPublishLock job is queued or running.
	bool Applying() const;
	// Anything queued, running, or finished and not yet polled.
	bool Idle() const;

	// Test only, off (0) unless set: every TakesPublishLock job the worker thread runs waits this long once it holds
	// the publish lock, before it reads, so a live test can do something while an apply runs (login_during_apply.sh;
	// an apply of the test server's content takes about a second). Never RunNow (the boot) nor a job run inline.
	// Stop cuts the wait short. World sets it from hailstorm.json testing.content_apply_hold_ms, capped at
	// kMaxTestHold, and warns at boot while it is on.
	static constexpr std::chrono::milliseconds kMaxTestHold{60000};
	void                      SetTestHold(std::chrono::milliseconds hold);
	std::chrono::milliseconds TestHold() const;

private:
	struct Job {
		ApplyInput in;
		Done       done;
	};
	ApplyOutput Run(const ApplyInput& in, bool on_worker = false);
	void        Work();
	void        RunAfter(const std::optional<AfterApply>& after);

	std::unique_ptr<ApplyStore>                     m_store;
	After                                           m_after;
	mutable std::mutex                              m_mutex;
	std::condition_variable                         m_wake;
	std::deque<Job>                                 m_jobs;
	std::deque<std::pair<Done, ApplyOutput>>        m_done;
	std::mutex                                      m_run; // one job at a time on the store
	size_t                                          m_applying = 0; // TakesPublishLock jobs queued or running
	size_t                                          m_working  = 0; // a job is running on the thread
	bool                                            m_running  = false;
	bool                                            m_stop     = false;
	std::atomic<int64_t>                            m_test_hold_ms{0};
	std::thread                                     m_thread;
};

} // namespace hs::content
