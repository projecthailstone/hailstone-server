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

// Character online leases and zone holder rows (docs/server/world-ha.md section 5; slice W5-4a).
//
// hs_character_online has one row per character that a process has loaded (state 1, held) or that is zoning
// (state 2, transit). A held row names its holder (an hs_holders row: holder_id and the epoch it had when it took
// the lease) and a lease_token, a random 64-bit number new at every acquire. A held lease is live while its holder
// row still has that epoch and heartbeated within holder_dead_s, by the DB server's clock. An acquire takes the row
// when there is none, it is in transit, its holder is dead, or its token is the one a ghost hand-over gave up;
// otherwise the answer is busy and the zone asks again until zone_in_wait_ms has passed.
//
// The pure parts (the acquire decision, the SQL text, the settings) and a MemoryStore are tested in
// tests/character_lease_test.h; DbStore is the thin wrapper over the SQL. Every statement here runs on the lease
// worker's own connection (zone/zone_leases.cpp), never on a zone thread.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class DBcore;
namespace Json { class Value; }

namespace hs::lease {

inline constexpr uint8_t kStateHeld    = 1;
inline constexpr uint8_t kStateTransit = 2;

inline constexpr uint8_t kKindWorld    = 1;
inline constexpr uint8_t kKindZoneHost = 2;

// Hailstorm:LeaseMode. Off: no lease is taken, released or reconciled. Shadow: leases are taken, released and logged,
// and a zone-in that would be refused is let in (after the same wait) with a log line. Enforce: it is refused.
enum class Mode : uint8_t { Off = 0, Shadow = 1, Enforce = 2 };
Mode ModeFromRule(int value);
const char* ModeName(Mode m);

// hailstorm.json "cluster" (step5-plan.md 1.8; world-ha.md 2.3). Values out of range keep the default.
struct Settings {
	uint32_t holder_heartbeat_ms = 2000;  // a holder's heartbeat interval
	uint32_t holder_dead_s       = 15;    // a held lease whose holder has not heartbeated this long is dead
	uint32_t zone_in_wait_ms     = 5000;  // how long a zone-in waits for a busy lease before it is refused
	uint32_t lease_reconcile_ms  = 10000; // how often a holder deletes its rows that no loaded client has
	uint32_t transit_s           = 60;    // a transit row (zoning) lasts this long
	// World only (world-ha.md 4.1, slice W5-4b): false keeps today's clears at every world boot; true boots warm
	// unless world was started with --cold-start, hs-control asked for a cold start, or the cluster is empty.
	bool     warm_boot           = false;
};
// Reads the keys present in `cluster` (an object, or anything else for the defaults).
Settings ParseSettings(const Json::Value& cluster);

// The custom migration (version 18, numbered at merge): the table in world-ha.md 5.2.
extern const char* const kCreateSql;

// ---- the acquire decision (world-ha.md 5.4) ----------------------------------------------------------------------

// The row an acquire found, locked.
struct Existing {
	uint8_t     state        = kStateHeld;
	std::string holder_id;
	uint64_t    holder_epoch = 0;
	uint64_t    lease_token  = 0;
	uint32_t    zone_id      = 0;
	uint32_t    instance_id  = 0;
	uint64_t    session_id   = 0;
	bool        live         = false; // held, and its holder row has the same epoch and a recent heartbeat
};

enum class Decision : uint8_t {
	TakeFree,     // no row
	TakeTransit,  // a transit row: the character is zoning, and arriving here
	TakeDead,     // a held row whose holder is dead (or gone, or restarted with a new epoch)
	TakeGhost,    // a live row whose token is the one the ghost hand-over gave up (same process, same character)
	TakeOwn,      // a live row that is already this acquire's (a retry after a lost answer)
	TakeForced,   // shadow mode at the end of the wait: taken although busy, and logged
	Busy,         // a live row held by another session
};
bool Takes(Decision d);
const char* DecisionName(Decision d);

// The acquire's decision. `replace_token` is the ghost's token (0: none); `force` is shadow mode's last try.
Decision Decide(
	const std::optional<Existing>& row, std::string_view holder_id, uint64_t holder_epoch, uint64_t token,
	uint64_t replace_token, bool force
);

// ---- requests ----------------------------------------------------------------------------------------------------

struct Holder {
	std::string holder_id;
	uint64_t    epoch = 0;
};

struct AcquireRequest {
	uint32_t character_id  = 0;
	uint32_t account_id    = 0;
	uint32_t zone_id       = 0;
	uint32_t instance_id   = 0;
	uint64_t session_id    = 0; // world's hailstone_session for this login (client-resume.md 5.2, slice C5-1)
	uint64_t token         = 0; // this acquire's lease_token, made by the zone (NewToken)
	uint64_t replace_token = 0; // the ghost's token it may replace (0: none)
	bool     force         = false;
};

struct AcquireOutcome {
	bool                    error     = false; // the DB failed (or a deadlock): try again like busy
	bool                    no_holder = false; // the lease worker has no holder row (could not start): nothing was asked
	Decision                decision = Decision::Busy;
	std::optional<Existing> before;           // the row the acquire found
};

// A random, non-zero 64-bit token (libsodium).
uint64_t NewToken();

// ---- SQL ---------------------------------------------------------------------------------------------------------

// The locking read of the acquire: the row, its holder's epoch and liveness.
std::string AcquireSelectSql(uint32_t character_id, uint32_t holder_dead_s);
// The acquire's write: the row becomes held by this holder with the request's token, zone and session.
std::string AcquireWriteSql(const Holder& holder, const AcquireRequest& r, std::string_view escaped_holder_id);
// Logout: the row goes, only when it is still this session's.
std::string ReleaseSql(std::string_view escaped_holder_id, uint64_t epoch, uint32_t character_id, uint64_t token);
// Zoning out: the row becomes transit to the target zone, only when it is still this session's.
std::string TransitSql(
	std::string_view escaped_holder_id, uint64_t epoch, uint32_t character_id, uint64_t token, uint32_t zone_id,
	uint32_t instance_id, uint32_t transit_s
);
// Reconcile: this holder's held rows older than 5 s that are not one of `keep` (character, token); then expired
// transit rows, any holder's.
std::string ReconcileHeldSql(
	std::string_view escaped_holder_id, uint64_t epoch, const std::vector<std::pair<uint32_t, uint64_t>>& keep
);
std::string ReconcileTransitSql();
// The move of a zone's held leases from one holder to another (planned move, crash takeover; world-ha.md 5.5).
std::string MoveUpdateSql(
	uint32_t zone_id, uint32_t instance_id, std::string_view escaped_from, uint64_t from_epoch,
	std::string_view escaped_to, uint64_t to_epoch
);
std::string MoveSelectSql(uint32_t zone_id, uint32_t instance_id, std::string_view escaped_to, uint64_t to_epoch);
// A crash takeover's move (zone-state.md 9.2, slice S5-20): every held row of the zone that `to` does not hold moves
// to it, whoever held it (the old owner is gone or fenced off: the zone's epoch is `to`'s now)
std::string TakeoverMoveSql(uint32_t zone_id, uint32_t instance_id, std::string_view escaped_to, uint64_t to_epoch);
// The held rows' save_seq in a zone (character_id, save_seq): a takeover's copy-or-DB choice (zone-state.md 9.4 step 2)
std::string HeldSaveSeqsSql(uint32_t zone_id, uint32_t instance_id);

// ---- holder rows (world-ha.md 5.1) -------------------------------------------------------------------------------

struct HolderRow {
	std::string holder_id;
	uint8_t     kind       = kKindZoneHost;
	uint64_t    epoch      = 0;
	std::string machine;
	uint32_t    pid        = 0;
	uint64_t    proc_start = 0;
	std::string build;
};

// INSERT ... ON DUPLICATE KEY UPDATE: a new epoch for the holder, started and heartbeated now (at start).
std::string HolderWriteSql(const HolderRow& row, std::string_view escaped_holder_id, std::string_view escaped_machine,
	std::string_view escaped_build);
// The plain INSERT a heartbeat that found its row missing sends: a row with this id written meanwhile is another
// process's (a duplicate key), never overwritten with our older epoch; that beat is Superseded.
std::string HolderInsertSql(const HolderRow& row, std::string_view escaped_holder_id, std::string_view escaped_machine,
	std::string_view escaped_build);
std::string HeartbeatSql(std::string_view escaped_holder_id, uint64_t epoch);
// Our row on clean exit, only when it is still ours.
std::string HolderDeleteSql(std::string_view escaped_holder_id, uint64_t epoch);
// Zone holder rows dead for a day that no lease names: what crashed zone processes left behind.
std::string HolderPruneSql();

enum class Heartbeat : uint8_t {
	Ok,         // our row, heartbeated
	Missing,    // no row: it was deleted (by hand, or housekeeping during a long DB outage); written again, same epoch
	Superseded, // the row has another epoch: another process started with this holder_id
	Error,      // the DB failed
};
const char* HeartbeatName(Heartbeat h);

// The zone process's holder id until zone hosts give hosts a configured name (zone-hosts.md): one per process, so a
// restarted zone never shares a row with the process it replaced. `nonce` is random per process start: two processes
// with the same hostname and pid (containers in other pid namespaces) still get different ids.
std::string ZoneHolderId(std::string_view machine, uint32_t pid, uint32_t nonce);
uint32_t NewNonce(); // random (libsodium)
// Field 22 of /proc/self/stat (start time in clock ticks since boot); 0 where unavailable.
uint64_t ProcStart();
std::string MachineName();

// ---- stores ------------------------------------------------------------------------------------------------------

class Store {
public:
	virtual ~Store() = default;

	virtual AcquireOutcome Acquire(const Holder& holder, const AcquireRequest& r, uint32_t holder_dead_s) = 0;
	// Rows affected (0 or 1), or nothing on a DB error.
	virtual std::optional<uint32_t> Release(const Holder& holder, uint32_t character_id, uint64_t token) = 0;
	virtual std::optional<uint32_t> Transit(
		const Holder& holder, uint32_t character_id, uint64_t token, uint32_t zone_id, uint32_t instance_id,
		uint32_t transit_s
	) = 0;
	// Rows deleted (held, then transit), or nothing on a DB error.
	virtual std::optional<uint32_t> Reconcile(
		const Holder& holder, const std::vector<std::pair<uint32_t, uint64_t>>& keep
	) = 0;
	// In one transaction: the zone's held rows of `from` move to `to`; returns the (character, token) pairs `to` now
	// holds in that zone. Nothing on a DB error (and nothing moved).
	virtual std::optional<std::vector<std::pair<uint32_t, uint64_t>>> MoveLeases(
		uint32_t zone_id, uint32_t instance_id, const Holder& from, const Holder& to
	) = 0;
	// A crash takeover (S5-20): in one transaction every held row of the zone moves to `to` (TakeoverMoveSql); returns
	// the (character, token) pairs `to` now holds in that zone and, in `moved`, how many rows changed holder.
	virtual std::optional<std::vector<std::pair<uint32_t, uint64_t>>> TakeoverLeases(
		uint32_t zone_id, uint32_t instance_id, const Holder& to, uint32_t& moved
	) = 0;

	virtual bool WriteHolder(const HolderRow& row) = 0;
	virtual Heartbeat HeartbeatHolder(const HolderRow& row) = 0;
	virtual bool DeleteHolder(const Holder& holder) = 0;
	virtual bool PruneHolders() = 0;

	// The row of one character (for logs and tests). Nothing when there is none or on an error.
	virtual std::optional<Existing> Read(uint32_t character_id, uint32_t holder_dead_s) = 0;
};

using Pairs = std::vector<std::pair<uint32_t, uint64_t>>; // (character_id, lease_token)

class DbStore : public Store {
public:
	explicit DbStore(DBcore& db) : m_db(db) {}

	AcquireOutcome Acquire(const Holder& holder, const AcquireRequest& r, uint32_t holder_dead_s) override;
	std::optional<uint32_t> Release(const Holder& holder, uint32_t character_id, uint64_t token) override;
	std::optional<uint32_t> Transit(
		const Holder& holder, uint32_t character_id, uint64_t token, uint32_t zone_id, uint32_t instance_id,
		uint32_t transit_s
	) override;
	std::optional<uint32_t> Reconcile(const Holder& holder, const std::vector<std::pair<uint32_t, uint64_t>>& keep) override;
	std::optional<std::vector<std::pair<uint32_t, uint64_t>>> MoveLeases(
		uint32_t zone_id, uint32_t instance_id, const Holder& from, const Holder& to
	) override;
	std::optional<std::vector<std::pair<uint32_t, uint64_t>>> TakeoverLeases(
		uint32_t zone_id, uint32_t instance_id, const Holder& to, uint32_t& moved
	) override;
	bool WriteHolder(const HolderRow& row) override;
	Heartbeat HeartbeatHolder(const HolderRow& row) override;
	bool DeleteHolder(const Holder& holder) override;
	bool PruneHolders() override;
	std::optional<Existing> Read(uint32_t character_id, uint32_t holder_dead_s) override;

private:
	DBcore& m_db;
	std::string Esc(std::string_view s);
};

// The two tables in memory, with a clock the tests move (milliseconds; the DB's NOW(3)). Several holders sharing one
// MemoryStore are several processes sharing one DB.
class MemoryStore : public Store {
public:
	struct Row {
		uint32_t    account_id    = 0;
		uint8_t     state         = kStateHeld;
		std::string holder_id;
		uint64_t    holder_epoch  = 0;
		uint64_t    lease_token   = 0;
		uint32_t    zone_id       = 0;
		uint32_t    instance_id   = 0;
		uint64_t    session_id    = 0;
		uint64_t    unit_seq      = 0;
		uint64_t    save_seq      = 0;
		uint64_t    transit_until = 0; // ms; transit only
		uint64_t    acquired_at   = 0; // ms
	};
	struct HolderState {
		uint8_t  kind         = kKindZoneHost;
		uint64_t epoch        = 0;
		uint64_t heartbeat_at = 0; // ms
	};

	std::map<uint32_t, Row>                         rows;
	std::map<std::string, HolderState, std::less<>> holders;
	uint64_t                                        now_ms = 1'000'000;
	bool                                            fail   = false; // every call fails, as on a DB error

	AcquireOutcome Acquire(const Holder& holder, const AcquireRequest& r, uint32_t holder_dead_s) override;
	std::optional<uint32_t> Release(const Holder& holder, uint32_t character_id, uint64_t token) override;
	std::optional<uint32_t> Transit(
		const Holder& holder, uint32_t character_id, uint64_t token, uint32_t zone_id, uint32_t instance_id,
		uint32_t transit_s
	) override;
	std::optional<uint32_t> Reconcile(const Holder& holder, const std::vector<std::pair<uint32_t, uint64_t>>& keep) override;
	std::optional<std::vector<std::pair<uint32_t, uint64_t>>> MoveLeases(
		uint32_t zone_id, uint32_t instance_id, const Holder& from, const Holder& to
	) override;
	std::optional<std::vector<std::pair<uint32_t, uint64_t>>> TakeoverLeases(
		uint32_t zone_id, uint32_t instance_id, const Holder& to, uint32_t& moved
	) override;
	bool WriteHolder(const HolderRow& row) override;
	Heartbeat HeartbeatHolder(const HolderRow& row) override;
	bool DeleteHolder(const Holder& holder) override;
	bool PruneHolders() override;
	std::optional<Existing> Read(uint32_t character_id, uint32_t holder_dead_s) override;

private:
	bool Live(const Row& r, uint32_t holder_dead_s) const;
};

// ---- the zone side (zone/zone_leases.cpp) ------------------------------------------------------------------------

// The acquires one zone's clients wait on (one per zone; zone/zone_leases.cpp keeps it beside the zone). Pure: the
// caller passes the clock (ms), says whether a client is still waiting, and carries out the steps it returns: Post an
// acquire to the lease worker, Grant (the load runs), Refuse (mode 2), Release a token whose acquire may still write.
//
// A busy answer is asked again every retry_ms until zone_in_wait_ms. Then mode 2 refuses; mode 1 (shadow) sends one
// forced acquire, and lets the player in without a lease if the DB gave no answer. The deadline holds even while an
// acquire is in flight (a hung DB connection): mode 2 refuses kInFlightGraceMs after it and releases the token (the
// release runs after the acquire on the worker, so a late write is undone); mode 1 lets the player in after
// kShadowGraceMs with the token kept, so a late write is a lease this session holds and releases.
class ZoneGate {
public:
	static constexpr uint64_t kInFlightGraceMs = 1000;
	static constexpr uint64_t kShadowGraceMs   = 2000; // room for the forced acquire's own lock wait (2 s)

	struct Step {
		enum class Kind : uint8_t { Post, Grant, Refuse, Release } kind = Kind::Post;
		uint32_t       entity_id = 0;
		AcquireRequest request;          // Post: what to send; the others: the request's character and token
		AcquireOutcome outcome;          // Grant/Refuse: the last answer (none: error set, no `before`)
		uint32_t       tries     = 0;
		bool           unanswered = false; // Grant/Refuse at the deadline with no usable answer (in flight, or DB errors)
		bool           keep_token = false; // Grant: the client keeps its token (a late write would be its lease)
	};
	// Is `entity_id` still a connecting client waiting on `token`?
	using Waiting = std::function<bool(uint32_t entity_id, uint64_t token)>;

	explicit ZoneGate(uint32_t zone_in_wait_ms = 5000, uint32_t retry_ms = 100)
		: m_wait_ms(zone_in_wait_ms), m_retry_ms(retry_ms) {}

	void SetWait(uint32_t zone_in_wait_ms) { m_wait_ms = zone_in_wait_ms; }
	// A client starts waiting: the Post step to send.
	Step Begin(uint32_t entity_id, const AcquireRequest& r, uint64_t now_ms);
	// The client went away or was retired: no step for it any more.
	void Forget(uint64_t token) { m_entries.erase(token); }
	// The zone shut down: nobody waits any more (each client's ~Client releases its token).
	void Clear() { m_entries.clear(); }
	size_t Size() const { return m_entries.size(); }
	bool Has(uint64_t token) const { return m_entries.count(token) != 0; }

	// The worker's answer to the acquire of `token`.
	std::vector<Step> OnAnswer(uint64_t token, const AcquireOutcome& outcome, Mode mode, uint64_t now_ms,
		const Waiting& waiting);
	// Each tick: retries, deadlines, clients gone.
	std::vector<Step> Tick(Mode mode, uint64_t now_ms, const Waiting& waiting);

private:
	struct Entry {
		uint32_t                      entity_id = 0;
		AcquireRequest                request;
		uint64_t                      deadline  = 0;
		uint64_t                      next      = 0;
		bool                          in_flight = false;
		bool                          forced    = false; // shadow's forced acquire was sent
		uint32_t                      tries     = 0;
		std::optional<AcquireOutcome> last;
	};
	Step Post(Entry& e);
	Step Finish(Step::Kind kind, const Entry& e) const;
	// The wait is over and nothing is in flight.
	void Expire(uint64_t token, Entry& e, Mode mode, std::vector<Step>& out);

	uint32_t                            m_wait_ms;
	uint32_t                            m_retry_ms;
	std::unordered_map<uint64_t, Entry> m_entries;
};

// Reconcile across the zones of one holder (a process today, a zone host later). A holder's reconcile deletes every
// held row of the holder that no zone of it keeps, so it must see the keep lists of all its zones, taken after the
// round opened: a round opens every interval_ms (or soon, at most once per soon_gap_ms, after a DropClient for a
// login the holder does not have), each registered zone answers with its (character, token) list on its next tick,
// and the last answer gives the merged list to run. A round that some zone does not answer within timeout_ms (a
// stalled zone) is dropped: nothing is deleted, the next one tries again. A zone that unregisters stops being waited
// for. Pure: the caller holds the lock and passes the clock (ms).
class ReconcileRounds {
public:
	explicit ReconcileRounds(uint32_t interval_ms = 10000, uint32_t soon_gap_ms = 1000, uint32_t timeout_ms = 2000)
		: m_interval_ms(interval_ms), m_soon_gap_ms(soon_gap_ms), m_timeout_ms(timeout_ms) {}

	void Register(uint32_t zone, uint64_t now_ms);
	// The merged list when this completes the open round.
	std::optional<Pairs> Unregister(uint32_t zone);
	void Soon() { m_soon = true; }
	// The round `zone` must answer now, opening one when due. Nothing: no answer wanted.
	std::optional<uint64_t> Due(uint32_t zone, uint64_t now_ms);
	// `zone`'s answer to `round`; the merged list when it was the last one.
	std::optional<Pairs> Submit(uint32_t zone, uint64_t round, const Pairs& keep);

	bool Open() const { return m_open; }
	uint64_t Dropped() const { return m_dropped; }

private:
	uint32_t           m_interval_ms;
	uint32_t           m_soon_gap_ms;
	uint32_t           m_timeout_ms;
	std::set<uint32_t> m_zones;
	std::set<uint32_t> m_waiting;
	Pairs              m_keep;
	uint64_t           m_round   = 0;
	uint64_t           m_started = 0;
	uint64_t           m_next    = 0; // 0: set at the first Register
	uint64_t           m_last    = 0;
	uint64_t           m_dropped = 0;
	bool               m_open    = false;
	bool               m_soon    = false;
	std::optional<Pairs> Close();
};

} // namespace hs::lease
