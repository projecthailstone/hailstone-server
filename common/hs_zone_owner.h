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

// Zone ownership: the epoch and the lease (docs/server/zone-state.md 9.2, 4 rule 1; slice S5-13).
//
// hs_zone_owner (player DB, custom migration) has one row per zone and instance: the owner's epoch, its host, the
// zone's uid era and the lease (lease_until, on the DB's clock). Every rule below uses the DB's clock only.
//   Take     a zone takes its zone at every boot: the row is made when missing, then epoch E -> E+1, host, a new uid
//            era (GREATEST(era + 1, UNIX_TIMESTAMP()): above every earlier era of the zone, also the boot-second eras
//            of S5-2) and the lease, in one UPDATE ... WHERE epoch = E (a race retries). A boot takes the zone also
//            from a live owner: the newest boot wins, as S5-14's interim did, now with a real epoch, and the old owner
//            finds the epoch moved at its next renewal (and stops, at Hailstorm:UnitMode 2 or more).
//   Renew    one process-wide renewer thread on its own connection, every ZoneState:OwnerRenewMS, for each zone it
//            owns: lease_until = NOW(3) + OwnerLeaseMS WHERE epoch = mine AND host = me. A zone is renewed only while
//            it boots or while its last tick ended (its tick page slot, the zone watch) within OwnerLeaseMS.
//   Verdict  held; moved (0 rows: another host took the epoch; at once); expired (no renewal for OwnerLeaseMS since
//            the send time of the last one that counted, so the zone stops before the DB's lease_until passes).
//   Action   the zone thread reads the verdict at each running tick: moved stops the zone (no save, no kick: StopKind
//            abandon) when Hailstorm:UnitMode is 2 or more; below that it logs "would stop" once per episode and runs
//            on (S5-13 changes nothing on a server that has not switched the fence on).
//   Reclaim  expired at 2 or more (a long tick of the zone's own code let the lease lapse; owner answer 2026-12-15,
//            S5-13b): the zone reads its row again; epoch and host unchanged (nobody took it) -> it takes the lease
//            again (the renewal's UPDATE ... WHERE epoch = mine AND host = me) and runs on; a moved row stops it; a
//            re-take that cannot be confirmed (a DB error, a row lock held past 1 s, held renewals) stops it as
//            before (cut from the DB, a takeover may follow). Only a lapse made of long-tick skips alone is tried:
//            one in which the renewer failed on the DB (or was held) stops at once without a statement, and the
//            re-take runs on a connection of its own with the renewer's short timeouts (2 s, no retry), so a zone
//            cut from the DB still stops about OwnerLeaseMS after its last renewal.
//   Release  a clean zone shutdown ends the lease (lease_until = NOW(3)); the epoch stays, so the next boot anywhere
//            takes E+1 at once.
//   Fence    a unit that wrote a zone-owned table has the zone as a participant (TouchZoneTables); just before its
//            COMMIT the fence reads SELECT epoch ... LOCK IN SHARE MODE and the unit rolls back unless it is the
//            zone's own epoch (CheckZone). A take waits for that shared lock, so it never slips between the check and
//            the commit.
//
// No zone code here: tests/zone_owner_test.h runs it with a scripted connection and (ZoneOwnerLiveTest) against
// MariaDB in a test schema.

#include "common/hs_db_unit.h"
#include "common/types.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

class DBcore;

namespace hs::zone_owner {

extern const char* const kCreateSql;
inline constexpr const char* kTable          = "hs_zone_owner";
inline constexpr const char* kMigrationCheck = "SHOW TABLES LIKE 'hs_zone_owner'";

// ZoneState:OwnerLeaseMS and ZoneState:OwnerRenewMS, kept in range: lease 500-60000 ms, renew 100 ms up to half the
// lease (a lease must outlive at least one failed renewal).
struct Settings {
	uint32 lease_ms = 3000;
	uint32 renew_ms = 1000;
};
Settings MakeSettings(int lease_ms, int renew_ms);

// This process's host id: <machine>-<pid> (until zone hosts have configured names, H5-6), at most 64 bytes.
std::string HostId();

// ---- the statements (tests read them; `host` is escaped already) ----
std::string EnsureRowSql(uint32 zone_id, uint32 instance_id);
std::string ReadSql(uint32 zone_id, uint32 instance_id);
std::string TakeSql(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, std::string_view host, uint32 lease_ms);
std::string RenewSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 lease_ms);
// A crash takeover (S5-20, zone-state.md 9.2): TakeSql's write, and with `require_expired` only once the lease has
// passed (lease_until <= NOW(3)): hs-control decided on the lease alone, so a live owner keeps its zone
std::string TakeOverSql(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, bool require_expired,
	std::string_view host, uint32 lease_ms);
// A planned move's source resuming (S5-17): epoch -> epoch + 1 only WHERE epoch = epoch AND host = host (the host and
// the uid era stay; the lease is renewed)
std::string FenceSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 lease_ms);
std::string ReleaseSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host);
std::string RaiseEraSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 era);
std::string CheckSql(uint32 zone_id, uint32 instance_id);

// The highest uid era (zone-state.md 4 rule 1: eras stay below 2^31).
inline constexpr uint32 kMaxEra = 0x7FFFFFFFu;

// A plain DBcore connection as the fence's statement interface (no unit: every statement commits on its own).
class DbConnection : public hs::db::FenceConnection {
public:
	explicit DbConnection(DBcore& db) : m_db(db) {}
	uint32 Exec(std::string_view sql, uint64& affected) override;
	uint32 Select(std::string_view sql, std::vector<hs::db::FenceRow>& rows) override;
	std::string Escape(std::string_view s) override;

private:
	DBcore& m_db;
};

// Errors after which a connection is dropped and made again (the server is gone, lost, or could not be reached).
bool IsConnectionError(uint32 error_number);

struct Row {
	bool        found   = false;
	uint64      epoch   = 0;
	std::string host;
	uint32      uid_era = 0;
	bool        live    = false; // lease_until is still ahead of the DB's NOW(3)
};
bool ReadRow(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, Row& out, std::string& error);

struct TakeResult {
	bool        ok      = false;
	uint64      epoch   = 0;
	uint32      uid_era = 0;
	Row         before;  // the row as the take found it (a live lease of another host: taken from a running owner)
	std::string error;
};
// Makes the row when missing, then takes epoch + 1 (up to three tries against a concurrent take).
TakeResult Take(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, std::string_view host, uint32 lease_ms);
// A planned move's step 5 (zone-state.md 7.2, slice S5-17): epoch expected -> expected + 1 only WHERE epoch = expected,
// one try. Not ok (error "the epoch moved ...") when the row is at another epoch: the move must not commit.
TakeResult TakeExact(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 expected_epoch,
	std::string_view host, uint32 lease_ms);

// A crash takeover's take on the backup (zone-state.md 9.2, slice S5-20): epoch expected -> expected + 1 only WHERE
// epoch = expected and, with `require_expired`, only WHERE the lease has expired; one try. Not ok when the row is at
// another epoch, or its lease is still live and the take needs it expired (the owner renewed: no takeover).
TakeResult TakeOver(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 expected_epoch,
	bool require_expired, std::string_view host, uint32 lease_ms);

// A planned move's source that resumes after it sent its final state (zone-state.md 7.2 and 7.4, S5-17): the commit
// point is the row, and only one of the two can pass it. The source takes epoch + 1 itself only WHERE the row is
// still (epoch, host); the target's step 5 (TakeExact, WHERE epoch = epoch) then fails. When the target took the
// zone first, the source's fence fails and `row` says who owns the zone (the source holds).
struct FenceResult {
	bool        ok    = false; // the source took epoch + 1: it resumes as the owner
	bool        error = false; // the DB did not answer: nothing is known (the zone stays frozen and tries again)
	uint64      epoch = 0;     // ok: the new epoch
	Row         row;           // not ok and no error: the row as it is now
	std::string why;
};
FenceResult Fence(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	uint32 lease_ms);

enum class RenewOutcome : uint8_t { Renewed, Moved, Error };
struct RenewResult {
	RenewOutcome outcome      = RenewOutcome::Error;
	Row          row;          // Moved: the row as it is now (row.found false: the row is gone)
	uint32       error_number = 0;
	std::string  error;
};
RenewResult Renew(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	uint32 lease_ms);
bool Release(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	std::string& error);
// The zone's uid counter wrapped (zone-state.md 4 rule 1): the row's era goes up to at least `era`.
bool RaiseEra(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	uint32 era, std::string& error);

// The zone participant's check at commit (zone-state.md 9.2), in the unit's transaction: the row's epoch must be
// `epoch`. False with `why` otherwise (and when it cannot be read).
bool CheckZone(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string& why);

// ---- the lease as the renewer sees it ----

enum class Verdict : uint8_t { Held, Moved, Expired };
const char* VerdictName(Verdict v); // "held", "moved", "expired"

struct Lease {
	uint32      zone_id     = 0;
	uint32      instance_id = 0;
	uint64      epoch       = 0;
	std::string host;
	uint32      lease_ms    = 3000;
	bool        booting     = true; // until the zone's boot ends: renewed without a tick
	uint64      running_ms  = 0;    // when the boot ended: a tick is expected from here
	uint64      last_ok_ms  = 0;    // the send time of the take or of the last renewal that counted
	uint64      renewals    = 0;
	bool        moved       = false; // another host took the epoch (or the row is gone): for good
	uint64      moved_epoch = 0;
	std::string moved_host;
	uint32      errors      = 0;     // consecutive rounds without a renewal (DB errors, held, no tick)
	std::string last_error;
	// Of `errors`, the rounds that failed on the DB (an error, no connection) or were held, not skipped for a long
	// tick (S5-13b review): a lapse with any of them is not a long tick alone, so Reclaim does not try the DB.
	uint32      db_errors   = 0;
	std::string last_db_error;
	uint64      hold_until_ms = 0;   // #zonestate owner hold: renewals skipped until then (a test's fault)
	uint32      pending_era   = 0;   // a counter wrap's era, written at the next round
};
// The lease's verdict at now_ms (the renewer's clock).
Verdict Judge(const Lease& lease, uint64 now_ms);

enum class Action : uint8_t { None, Stop, WouldStop };
const char* ActionName(Action a); // "none", "stop", "would stop"
// What the zone does with a verdict: moved and expired stop it only at Hailstorm:UnitMode 2 or more (expired first
// goes through Reclaim, which may keep the zone: S5-13b).
Action Decide(Verdict v, int unit_mode);

// ---- a lapsed lease taken again (S5-13b) ----

// The renewal's statement with a lock wait of 1 s (MariaDB SET STATEMENT): the zone thread sends it on its own
// connection, which waits longer by default.
std::string RetakeSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 lease_ms);

enum class RetakeOutcome : uint8_t { Retaken, Moved, Error };
struct RetakeResult {
	RetakeOutcome outcome = RetakeOutcome::Error;
	Row           row;   // Moved: the row as it is now (row.found false: the row is gone)
	std::string   error;
};
// Reads the row; when its epoch and host are still `epoch` and `host`, takes the lease again with the conditional
// UPDATE (RetakeSql). A take by another host between the read and the update makes the update change nothing: the
// row is read again and the result is Moved (the re-take loses cleanly; the other host's take stands).
RetakeResult Retake(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch,
	std::string_view host, uint32 lease_ms);

// The zone's last activity for the renewer: its last tick end, plus the DB time since that tick end (`db_ms`, the
// zone watch's DbMs, at most the time since the tick end). A zone waiting on a statement is not hung (the watchdog
// never counts DB time against a zone either, owner answer 4.3), so a slow statement does not let its lease lapse;
// the fence still guards what it writes. 0 when no tick ended yet.
uint64 LastActivity(uint64 tick_end, uint64 db_ms, uint64 now_ms);

// The process's renewer: one thread, one connection, every zone of the process that took its zone. RenewOnce is the
// round (tests call it with a scripted connection and their own clock); Start runs it on a thread.
class Renewer {
public:
	// The zone's last activity at now_ms on the renewer's clock (its last tick end, moved on by the DB time since
	// it: LastActivity); 0: none yet. Called only under the renewer's mutex, so it never runs after Remove returned.
	using TickFn    = std::function<uint64(uint64 now_ms)>;
	using ConnectFn = std::function<std::unique_ptr<hs::db::FenceConnection>()>; // nullptr: could not connect
	using ClockFn   = std::function<uint64()>;

	Renewer() = default;
	~Renewer();
	Renewer(const Renewer&)            = delete;
	Renewer& operator=(const Renewer&) = delete;

	// A zone took its zone at now_ms: renewed from now on (while it boots, with no tick). Its id (>= 1).
	uint64 Add(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string host, uint32 lease_ms, uint64 now_ms,
		TickFn last_tick_end);
	// The zone's boot ended: from now on it is renewed only while its last tick ended within its lease.
	void Running(uint64 id, uint64 now_ms);
	// The zone is forgotten: once this returns its tick function is never called again (the caller may free what
	// it reads), also by a round under way.
	void Remove(uint64 id);
	std::optional<Lease> Get(uint64 id) const;
	size_t Count() const;
	// A test's fault (#zonestate owner hold): no renewal of this zone until until_ms.
	void HoldRenewals(uint64 id, uint64 until_ms);
	void PostEra(uint64 id, uint32 era);
	// The zone took its lapsed lease again (Retake) with a statement sent at sent_ms: held from there, its errors
	// cleared. False when the renewer has it moved meanwhile, or no longer has it.
	bool Retaken(uint64 id, uint64 epoch, uint64 sent_ms);
	// The zone found its row moved (Retake): moved for good, as a renewal that found it.
	void MarkMoved(uint64 id, uint64 epoch, const Row& row);

	// One round at now_ms on `conn` (nullptr: no connection). True when the connection must be dropped.
	bool RenewOnce(hs::db::FenceConnection* conn, uint64 now_ms);

	// The thread: a round every period_ms on a connection from `connect` (made again after a connection error).
	void Start(ConnectFn connect, ClockFn clock, uint32 period_ms);
	void Stop();
	bool Started() const { return m_thread.joinable(); }
	void SetPeriod(uint32 period_ms);

private:
	void Run();

	mutable std::mutex       m_mutex;
	std::condition_variable  m_cv;
	std::map<uint64, Lease>  m_leases;
	std::map<uint64, TickFn> m_ticks;
	uint64                   m_next_id = 1;
	bool                     m_stop    = false;
	uint32                   m_period_ms = 1000;
	ConnectFn                m_connect;
	ClockFn                  m_clock;
	std::thread              m_thread;
};

// The zone thread's answer to an expired verdict at Hailstorm:UnitMode 2 or more (S5-13b): Retake on a connection
// from `connect` (the statement sent at now_ms) and tell the renewer. Held: re-taken, the zone runs on. Moved: another
// host took the zone (or the row is gone), stop. Expired: not confirmed (a DB error, no connection, held renewals,
// the zone unknown), stop. When the renewer's failures in this lapse include DB errors or held rounds (db_errors),
// the lapse is not a long tick alone: Expired at once, `connect` is never called (a zone cut from the DB must not
// wait on it). `connect` must give a connection with short timeouts and no retry (the renewer's). `why` says what
// happened (for the log).
Verdict Reclaim(Renewer& renewer, uint64 id, const Renewer::ConnectFn& connect, uint64 now_ms, std::string& why);

// ---- the zone thread's zone (for TouchZoneTables; common code that writes zone-owned tables has no zone) ----

// The calling thread runs this zone now (0, 0: none). The zone sets it when it takes its zone and clears it at its end.
void SetThreadZone(uint32 zone_id, uint32 instance_id);
// A zone-owned table (zone-state.md 9.2: hs_ground_items, object_contents, respawn_times, merchantlist_temp, spawn
// conditions, zone_state_spawns; hs_zone_effects adds its own zone) is written now: the thread's zone is a participant
// of the open unit (hs::db::AddZoneParticipant), fenced at commit. Nothing without a zone or a unit.
void TouchZoneTables();

} // namespace hs::zone_owner
