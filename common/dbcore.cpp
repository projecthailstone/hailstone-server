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
#include "dbcore.h"

#include "common/database/db_roles.h"
#include "common/eqemu_logsys.h"
#include "common/hs_zone_watch.h"
#include "common/misc_functions.h"
#include "common/mysql_stmt.h"
#include "common/strings.h"
#include "common/timer.h"
#include "common/types.h"

#include "mysqld_error.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#ifdef _EQDEBUG
#define DEBUG_MYSQL_QUERIES 0
#else
#define DEBUG_MYSQL_QUERIES 0
#endif

// The handle's memory is ours, not the library's: mysql_init(nullptr) would make mysql_close free it, and Open()'s
// reconnect (mysql_close, then mysql_init on the same pointer) would then write into freed memory and keep using it.
// With our own block, mysql_close only releases what the handle holds and the address stays the same, which matters
// because SetMySQL shares the pointer (content_db).
namespace hs::db {
namespace {
std::once_flag      g_library_once;
bool                g_library_ok = false;
std::atomic<uint64> g_thread_inits{0};
std::atomic<uint64> g_thread_ends{0};

// The process's main thread: dynamic initialisation of this file's statics runs on it. Read only in ~ThreadGuard, at
// a thread's or the process's end, long after it is set (whatever order the statics were made in).
const std::thread::id g_main_thread = std::this_thread::get_id();

bool OnMainThread()
{
	return std::this_thread::get_id() == g_main_thread;
}

// One per thread that used the library: mysql_thread_end when the thread ends (see ThreadInit in dbcore.h). Not on
// the main thread: its thread_locals are destroyed when main returns, before the statics, so the connections with
// static storage (the zone host's, world's, ucs's and loginserver's globals) would close after its
// mysql_thread_end. The process ends there anyway, which frees the main thread's per-thread state.
struct ThreadGuard {
	ThreadGuard()
	{
		mysql_thread_init();
		g_thread_inits.fetch_add(1, std::memory_order_relaxed);
	}
	~ThreadGuard()
	{
		if (OnMainThread()) {
			return;
		}
		mysql_thread_end();
		g_thread_ends.fetch_add(1, std::memory_order_relaxed);
	}
	ThreadGuard(const ThreadGuard&)            = delete;
	ThreadGuard& operator=(const ThreadGuard&) = delete;
};

thread_local constinit bool t_thread_inited = false;
} // namespace

bool LibraryInit()
{
	std::call_once(g_library_once, [] { g_library_ok = mysql_library_init(0, nullptr, nullptr) == 0; });
	return g_library_ok;
}

void ThreadInit()
{
	if (t_thread_inited) {
		return;
	}
	LibraryInit(); // mysql_thread_init needs the library
	static thread_local ThreadGuard guard; // built here, the first time on this thread; ends with the thread
	t_thread_inited = true;
}

ThreadCounts LibraryThreads()
{
	return {g_thread_inits.load(std::memory_order_relaxed), g_thread_ends.load(std::memory_order_relaxed)};
}

bool ThreadInitedHere()
{
	return t_thread_inited;
}

bool ThreadEndsAtExit()
{
	return !OnMainThread();
}
} // namespace hs::db

DBcore::DBcore()
	: mysql(new MYSQL{})
	, m_mutex(std::make_shared<Mutex>())
{
	// hailstorm (H5-3c): the library once per process and this thread once, before mysql_init (which would run
	// mysql_library_init itself, unguarded, the first time)
	hs::db::ThreadInit();
	mysql_init(mysql);
}

DBcore::~DBcore()
{
	/**
	 * This prevents us from doing a double free in multi-tenancy setups where we
	 * are re-using the default database connection pointer when we dont have an
	 * external configuration setup ex: (content_database)
	 */
	if (mysqlOwner) {
		mysql_close(mysql);
		delete mysql;
	}
}

namespace {
std::atomic<DBcore::QueryGate> s_query_gate{nullptr};
thread_local bool              t_in_gate = false; // the gate's own log line must not ask the gate again
} // namespace

void DBcore::SetQueryGate(QueryGate gate)
{
	s_query_gate.store(gate);
}

bool DBcore::GateAllows()
{
	const auto gate = s_query_gate.load(std::memory_order_acquire);
	if (!gate || t_in_gate) {
		return true;
	}
	t_in_gate     = true;
	const bool ok = gate();
	t_in_gate     = false;
	return ok;
}

// Sends the MySQL server a keepalive
void DBcore::ping()
{
	if (!m_mutex->try_lock())
	{
		// well, if's it's locked, someone's using it. If someone's using it, it doesnt need a keepalive
		return;
	}

	// DBT: a held session is not pinged (it would connect or wait); a ping that waited for an answer that did not
	// come takes the session down as a statement's would
	if (!HeldDown() && pStatus == Connected) {
		const uint64 start = NowMs();
		if (mysql_ping(mysql) != 0 && m_hold->hold_ms) {
			const uint32 e = mysql_errno(mysql);
			if ((e == CR_SERVER_LOST || e == CR_SERVER_GONE_ERROR) &&
			    NowMs() - start >= DBcoreOptions::kSlowFailMs) {
				pStatus = Error;
				GoDownLocked(fmt::format("a ping got no answer for {} ms (error {})", NowMs() - start, e));
			}
		}
	}
	m_mutex->unlock();
}

MySQLRequestResult DBcore::QueryDatabase(const std::string& query, bool retryOnFailureOnce)
{
	auto r = QueryDatabase(query.c_str(), query.length(), retryOnFailureOnce);
	return r;
}

bool DBcore::DoesTableExist(const std::string& table_name)
{
	auto results = QueryDatabase(fmt::format("SHOW TABLES LIKE '{}'", table_name));

	return results.RowCount() > 0;
}

MySQLRequestResult DBcore::QueryDatabase(const char *query, uint32 querylen, bool retryOnFailureOnce)
{
	// the zone watchdog's phase marker (zone-hosts.md 4.7, H5-4c): a zone waiting here is in a DB stall, not stuck in
	// game code. The wait for the connection's mutex and a reconnect count too.
	hs::watchdog::PhaseScope db_phase(hs::watchdog::TickPhase::Db);
	BenchTimer timer;
	timer.reset();

	// A split server's runtime and logs tables live in their own schemas (common/database/db_roles.h).
	std::string qualified;
	if (hs::db::QualifyTables(std::string_view(query, querylen), qualified)) {
		query    = qualified.c_str();
		querylen = static_cast<uint32>(qualified.size());
	}

	// DBT review: a session another thread is using (the host's, during that thread's timeout) is not waited for when
	// this thread already holds its server: the statement fails at once, as a held one does. Not inside this thread's
	// unit or strict transaction (their failure is recorded under the mutex below).
	std::unique_lock<Mutex> lock(*m_mutex, std::defer_lock);
	if (!lock.try_lock()) {
		if (m_hold->hold_ms.load() && !m_strict_transaction_active && !UnitActiveHere() && ThreadHeld(NowMs())) {
			return HeldResult();
		}
		lock.lock();
	}

	if (!m_options.retry_once) {
		retryOnFailureOnce = false;
	}

	// hailstorm (W5-5b): the unit open on this connection for this thread (world-ha.md 6.3). A write begins its
	// transaction; after a failure only reads run; DDL in a begun unit is refused; nothing in a begun unit is retried
	// on a new session (the transaction is gone with the old one).
	auto&      unit    = *m_unit;
	const bool in_unit = UnitActiveHere();
	if (in_unit) {
		const auto kind = hs::db::ClassifyStatement(std::string_view(query, querylen));
		if (kind == hs::db::StatementKind::Write || kind == hs::db::StatementKind::Ddl) {
			unit.attempted = true; // W5-5d: a unit that could not begin poisons too (its writes were refused)
		}
		if ((kind == hs::db::StatementKind::Write || kind == hs::db::StatementKind::Ddl) && unit.failed) {
			return UnitRefusal("the unit [" + unit.label + "] failed earlier (" + unit.reason + ")");
		}
		if (kind == hs::db::StatementKind::Ddl && unit.begun) {
			++hs::db::Stats().ddl_refused;
			UnitFailLocked("DDL refused inside a begun unit");
			LogError("[units] Refused DDL inside unit [{}], which is rolled back: [{}]", unit.label,
			         std::string(query, std::min<uint32>(querylen, 200)));
			return UnitRefusal("DDL is not allowed inside a unit that has written (world-ha.md 6.3)");
		}
		if (kind == hs::db::StatementKind::Write || (kind == hs::db::StatementKind::LockingRead && !unit.failed)) {
			// a locking read begins the transaction too: in autocommit its row lock would end with the statement, and
			// the read-modify-write sections that lock a row first (fellowship rosters, shroud assignments) need it
			// held until the unit commits, as their own transaction held it before units
			if (!unit.begun && !UnitBeginLocked()) {
				return UnitRefusal("the unit [" + unit.label + "] could not begin (" + unit.reason + ")");
			}
			if (kind == hs::db::StatementKind::Write) {
				++unit.writes;
			}
		}
		if (unit.begun) {
			retryOnFailureOnce = false;
		}
	}

	if (m_strict_transaction_active && m_strict_transaction_failed) {
		return {};
	}

	// Reconnect if we are not connected before hand.
	if (pStatus != Connected && !m_statement_hook) {
		if (m_strict_transaction_active) {
			m_strict_transaction_failed = true;
			return {};
		}
		if (in_unit && unit.begun) {
			UnitFailLocked("connection lost");
			return {};
		}
		Open();
	}

	// hailstorm (W5-1b): world's write gate, right before the statement leaves (after any wait for the connection's
	// mutex), the retry below included (it comes through here again)
	if (!GateAllows()) {
		return {};
	}

	// hailstorm (D5-13): a content read may be answered by the content reader (common/database/content_reads.h)
	if (m_route) {
		// a unit pins its statements only once it has begun (holds a transaction): before its first write, its reads
		// run in autocommit like any other, so the catch-all unit (UnitMode >= 1) does not hide every tick read
		const bool pinned = m_strict_transaction_active || (in_unit && unit.begun);
		if (auto routed = m_route->Route(std::string_view(query, querylen), pinned)) {
			return std::move(*routed);
		}
	}

	// request query. != 0 indicates some kind of error.
	if (const uint32 errorNumber = Send(query, querylen); errorNumber != 0) {
		if (m_strict_transaction_active) {
			m_strict_transaction_failed = true;
			retryOnFailureOnce = false;
		}
		if (in_unit && ((unit.begun && hs::db::IsUnitFatalError(errorNumber)) || unit.strict_depth > 0)) {
			UnitFailLocked(fmt::format("error {}", errorNumber));
		}

		if (errorNumber == CR_SERVER_GONE_ERROR) {
			pStatus = Error;
		}

		// error appears to be a disconnect error, may need to try again.
		if (errorNumber == CR_SERVER_LOST || errorNumber == CR_SERVER_GONE_ERROR) {

			// DBT: with the down hold on, a statement that timed out (or was refused by the hold) is not sent again:
			// the retry would only wait again
			if (retryOnFailureOnce && !(m_hold->hold_ms && (m_last_send_slow || m_last_send_held))) {
				LogInfo("Database Error: Lost connection, attempting to recover");
				MySQLRequestResult requestResult = QueryDatabase(query, querylen, false);

				if (requestResult.Success()) {
					LogInfo("Reconnection to database successful");
					return requestResult;
				}

			}

			pStatus = Error;

			auto errorBuffer = new char[MYSQL_ERRMSG_SIZE];

			snprintf(errorBuffer, MYSQL_ERRMSG_SIZE, "#%i: %s", errorNumber, LastErrorText(errorNumber).c_str());

			return MySQLRequestResult(nullptr, 0, 0, 0, 0, errorNumber, errorBuffer);
		}

		auto errorBuffer = new char[MYSQL_ERRMSG_SIZE];
		snprintf(errorBuffer, MYSQL_ERRMSG_SIZE, "#%i: %s", errorNumber, LastErrorText(errorNumber).c_str());

		/**
		 * Error logging
		 */
		if (query[0] != '\0' && m_log_errors) {
			LogMySQLError("MySQL Error ({}) [{}] Query [{}]", errorNumber, LastErrorText(errorNumber), query);
		}

		return MySQLRequestResult(nullptr, 0, 0, 0, 0, errorNumber, errorBuffer);
	}

	if (m_statement_hook) { // tests: no server, no result set
		return MySQLRequestResult(nullptr);
	}

	// successful query. get results.
	MYSQL_RES *res     = mysql_store_result(mysql);
	uint32    rowCount = 0;

	if (res != nullptr) {
		rowCount = (uint32) mysql_num_rows(res);
	}

	MySQLRequestResult requestResult(
		res,
		(uint32) mysql_affected_rows(mysql),
		rowCount,
		(uint32) mysql_field_count(mysql),
		(uint32) mysql_insert_id(mysql)
	);

	if (EQEmuLogSys::Instance()->log_settings[Logs::MySQLQuery].is_category_enabled == 1) {
		if ((strncasecmp(query, "select", 6) == 0)) {
			LogMySQLQuery(
				"{0} -- ({1} row{2} returned) ({3}s)",
				query,
				requestResult.RowCount(),
				requestResult.RowCount() == 1 ? "" : "s",
				std::to_string(timer.elapsed())
			);
		}
		else {
			LogMySQLQuery(
				"{0} -- ({1} row{2} affected) ({3}s)",
				query,
				requestResult.RowsAffected(),
				requestResult.RowsAffected() == 1 ? "" : "s",
				std::to_string(timer.elapsed())
			);
		}
	}

	return requestResult;
}

uint32 DBcore::Send(const char* query, uint32 len)
{
	hs::watchdog::PhaseScope db_phase(hs::watchdog::TickPhase::Db); // the units' own statements too (H5-4c)
	m_last_send_slow = false;
	// DBT: a session held down sends nothing; the caller's error paths run as for a gone session
	m_last_send_held = HeldDown();
	if (m_last_send_held) {
		pStatus = Error;
		return CR_SERVER_GONE_ERROR;
	}
	const uint64 start = m_hold->hold_ms ? NowMs() : 0;
	uint32       e     = 0;
	if (m_statement_hook) {
		e = m_statement_hook(std::string_view(query, len));
	}
	else if (mysql_real_query(mysql, query, len) != 0) {
		e = mysql_errno(mysql);
		if (!e) {
			e = CR_SERVER_LOST; // an error with no number is treated as a lost connection
		}
	}
	if (e == 0) {
		m_hold->down_until_ms = 0; // an answer: the episode, if any, ended
		EndThreadHold();
	}
	else if (m_hold->hold_ms && (e == CR_SERVER_LOST || e == CR_SERVER_GONE_ERROR)) {
		const uint64 waited = NowMs() - start;
		if (waited >= DBcoreOptions::kSlowFailMs) {
			m_last_send_slow = true;
			pStatus          = Error;
			GoDownLocked(fmt::format("a statement got no answer for {} ms (error {})", waited, e));
		}
	}
	return e;
}

uint64 DBcore::NowMs() const
{
	if (m_clock) {
		return m_clock();
	}
	return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

namespace {
// DBT review: the calling thread's holds by DB server ("host:port" -> held until, ms). Empty unless a session with the
// down hold went down on this thread, so a statement's check costs nothing in normal running.
thread_local std::vector<std::pair<std::string, uint64>> t_server_holds;
} // namespace

void DBcore::ClearThreadHoldsForTest()
{
	t_server_holds.clear();
}

std::string DBcore::ServerKey() const
{
	return fmt::format("{}:{}", m_host, pPort);
}

bool DBcore::ThreadHeld(uint64 now) const
{
	if (t_server_holds.empty()) {
		return false;
	}
	const auto key = ServerKey();
	for (const auto& [k, until] : t_server_holds) {
		if (k == key) {
			return now < until;
		}
	}
	return false;
}

void DBcore::EndThreadHold() const
{
	if (t_server_holds.empty()) {
		return;
	}
	const auto key = ServerKey();
	std::erase_if(t_server_holds, [&](const auto& e) { return e.first == key; });
}

bool DBcore::HeldDown() const
{
	const auto& h = *m_hold;
	if (!h.hold_ms) {
		return false;
	}
	const uint64 now = NowMs();
	return (h.down_until_ms && now < h.down_until_ms) || ThreadHeld(now);
}

MySQLRequestResult DBcore::HeldResult() const
{
	auto buf = new char[MYSQL_ERRMSG_SIZE];
	snprintf(buf, MYSQL_ERRMSG_SIZE, "#%i: the DB connection is held down after a failure (for %u ms at most)",
	         CR_SERVER_GONE_ERROR, m_hold->hold_ms.load());
	return MySQLRequestResult(nullptr, 0, 0, 0, 0, CR_SERVER_GONE_ERROR, buf);
}

void DBcore::GoDownLocked(std::string_view why)
{
	auto& h = *m_hold;
	if (!h.hold_ms) {
		return;
	}
	const bool new_episode = h.down_until_ms == 0;
	h.down_until_ms        = NowMs() + h.hold_ms;
	// the thread's other sessions to this server fail at once too (one timeout per tick, not one per session)
	const auto key = ServerKey();
	auto       it  = std::find_if(t_server_holds.begin(), t_server_holds.end(), [&](const auto& e) { return e.first == key; });
	if (it == t_server_holds.end()) {
		t_server_holds.emplace_back(key, h.down_until_ms);
	}
	else {
		it->second = h.down_until_ms;
	}
	if (new_episode) {
		++h.episodes;
		if (m_log_errors) {
			LogWarning(
				"[db] The DB connection [{}] is down: {}. Its statements, and this thread's on its other connections "
				"to that DB server, fail at once for [{}] ms, then it connects again (the down hold, zone-state.md "
				"16.17)", m_host.empty() ? "shared" : m_host, why, h.hold_ms.load()
			);
		}
	}
}

std::string DBcore::LastErrorText(uint32 error_number) const
{
	if (m_last_send_held) {
		return fmt::format("the DB connection is held down after a failure (for {} ms at most)", m_hold->hold_ms.load());
	}
	if (m_statement_hook) {
		return fmt::format("test error {}", error_number);
	}
	return mysql_error(mysql);
}

MySQLRequestResult DBcore::UnitRefusal(const std::string& why) const
{
	auto buf = new char[MYSQL_ERRMSG_SIZE];
	snprintf(buf, MYSQL_ERRMSG_SIZE, "#%i: %s", ER_OPTION_PREVENTS_STATEMENT, why.c_str());
	return MySQLRequestResult(nullptr, 0, 0, 0, 0, ER_OPTION_PREVENTS_STATEMENT, buf);
}

// ---- units (W5-5b) -----------------------------------------------------------------------------------------------

bool DBcore::UnitActiveHere() const
{
	const auto& u = *m_unit;
	return u.open && !u.suspended && u.thread == std::this_thread::get_id();
}

// Expects m_mutex locked. START TRANSACTION through the same path every statement takes (gate, connection check).
bool DBcore::UnitBeginLocked()
{
	auto& u = *m_unit;
	if (pStatus != Connected && !m_statement_hook) {
		Open();
		if (pStatus != Connected) {
			UnitFailLocked("no connection at begin");
			return false;
		}
	}
	if (!GateAllows()) {
		UnitFailLocked("write gate closed");
		return false;
	}
	if (const uint32 e = Send("START TRANSACTION", 17); e != 0) {
		if (e == CR_SERVER_GONE_ERROR || e == CR_SERVER_LOST) {
			pStatus = Error;
		}
		UnitFailLocked(fmt::format("begin failed, error {}", e));
		return false;
	}
	u.begun    = true;
	u.begun_at = std::chrono::steady_clock::now();
	return true;
}

void DBcore::UnitFailLocked(std::string_view reason)
{
	auto& u = *m_unit;
	if (!u.failed) {
		u.failed = true;
		u.reason = std::string(reason);
	}
}

void DBcore::UnitFail(std::string_view reason)
{
	std::scoped_lock lock(*m_mutex);
	if (m_unit->open && !m_unit->suspended) { // suspended: the failing call ran outside it (OutsideUnit)
		UnitFailLocked(reason);
	}
}

namespace {
// W5-5d: a poisoned character, or one this unit refuses, is never a participant (world-ha.md 6.5: a unit opened for a
// poisoned client does not add it; its partner's writes go through)
bool AddParticipantTo(hs::db::UnitState& u, uint32 character_id)
{
	if (!character_id) {
		return false;
	}
	auto& r = u.refused;
	if (std::find(r.begin(), r.end(), character_id) != r.end()) {
		return false;
	}
	if (hs::db::PoisonedHere(character_id)) {
		r.push_back(character_id);
		return false;
	}
	auto& p = u.participants;
	if (std::find(p.begin(), p.end(), character_id) == p.end()) {
		p.push_back(character_id);
	}
	return true;
}
} // namespace

void DBcore::UnitAddParticipant(uint32 character_id)
{
	if (!character_id) {
		return;
	}
	std::scoped_lock lock(*m_mutex);
	AddParticipantTo(*m_unit, character_id);
}

void DBcore::UnitRefuse(uint32 character_id)
{
	if (!character_id) {
		return;
	}
	std::scoped_lock lock(*m_mutex);
	auto& u = *m_unit;
	std::erase(u.participants, character_id);
	std::erase(u.full_saves, character_id);
	if (std::find(u.refused.begin(), u.refused.end(), character_id) == u.refused.end()) {
		u.refused.push_back(character_id);
	}
}

void DBcore::UnitNoteItem(const hs::db::ItemNote& note)
{
	std::scoped_lock lock(*m_mutex);
	auto& u = *m_unit;
	for (auto& n : u.items) { // the slot's last content counts (SaveInventory goes through UpdateInventorySlot)
		if (n.character_id == note.character_id && n.slot == note.slot) {
			n = note;
			return;
		}
	}
	if (u.items.size() + u.coins.size() >= hs::db::kMaxNotes) {
		++u.notes_dropped;
		return;
	}
	u.items.push_back(note);
}

void DBcore::UnitNoteCoin(const hs::db::CoinNote& note)
{
	std::scoped_lock lock(*m_mutex);
	auto& u = *m_unit;
	for (auto& n : u.coins) {
		if (n.character_id == note.character_id) {
			n = note;
			return;
		}
	}
	if (u.items.size() + u.coins.size() >= hs::db::kMaxNotes) {
		++u.notes_dropped;
		return;
	}
	u.coins.push_back(note);
}

void DBcore::UnitNoteCorpse(uint32 owner_character_id)
{
	std::scoped_lock lock(*m_mutex);
	auto&            c = m_unit->corpse_owners;
	if (std::find(c.begin(), c.end(), owner_character_id) == c.end()) {
		c.push_back(owner_character_id);
	}
}

void DBcore::UnitMarkFullSave(uint32 character_id)
{
	if (!character_id) {
		return;
	}
	std::scoped_lock lock(*m_mutex);
	if (!AddParticipantTo(*m_unit, character_id)) {
		return;
	}
	auto& f = m_unit->full_saves;
	if (std::find(f.begin(), f.end(), character_id) == f.end()) {
		f.push_back(character_id);
	}
}

void DBcore::UnitAddZone(uint32 zone_id, uint32 instance_id)
{
	std::scoped_lock lock(*m_mutex);
	auto&            z = m_unit->zones;
	const auto       p = std::make_pair(zone_id, instance_id);
	if (std::find(z.begin(), z.end(), p) == z.end()) {
		z.push_back(p);
	}
}

// The fence's statements (W5-5c): sent on this connection inside the unit's begun transaction, as the unit's own
// statements are, with m_mutex held by the caller. Not through QueryDatabase: they are the unit's machinery, not its
// writes.
class DBcore::UnitFenceConnection : public hs::db::FenceConnection {
public:
	explicit UnitFenceConnection(DBcore& db) : m_db(db) {}

	uint32 Exec(std::string_view sql, uint64& affected) override
	{
		affected = 0;
		std::vector<hs::db::FenceRow> rows;
		return Run(sql, affected, rows);
	}

	uint32 Select(std::string_view sql, std::vector<hs::db::FenceRow>& rows) override
	{
		uint64 affected = 0;
		rows.clear();
		return Run(sql, affected, rows);
	}

	std::string Escape(std::string_view s) override
	{
		if (m_db.m_statement_hook) {
			return Strings::Escape(std::string(s));
		}
		std::string out(s.size() * 2 + 1, '\0');
		const auto  n = mysql_real_escape_string(m_db.mysql, out.data(), s.data(), static_cast<unsigned long>(s.size()));
		out.resize(n);
		return out;
	}

private:
	DBcore& m_db;

	uint32 Run(std::string_view sql_in, uint64& affected, std::vector<hs::db::FenceRow>& rows)
	{
		std::string qualified;
		std::string sql(sql_in);
		if (hs::db::QualifyTables(sql, qualified)) {
			sql = std::move(qualified);
		}
		if (m_db.pStatus != Connected && !m_db.m_statement_hook) {
			return CR_SERVER_GONE_ERROR;
		}
		const uint32 e = m_db.Send(sql.c_str(), static_cast<uint32>(sql.size()));
		if (e != 0) {
			if (e == CR_SERVER_GONE_ERROR || e == CR_SERVER_LOST) {
				m_db.pStatus = Error;
			}
			LogMySQLError("MySQL Error ({}) [{}] in the unit fence: [{}]", e, m_db.LastErrorText(e), sql);
			return e;
		}
		if (m_db.m_statement_hook) {
			if (m_db.m_answer_hook) {
				auto a   = m_db.m_answer_hook(sql);
				affected = a.affected;
				rows     = std::move(a.rows);
			}
			else {
				affected = 1;
			}
			return 0;
		}
		MYSQL_RES* res = mysql_store_result(m_db.mysql);
		if (res) {
			const unsigned int fields = mysql_num_fields(res);
			while (MYSQL_ROW r = mysql_fetch_row(res)) {
				hs::db::FenceRow row(fields);
				for (unsigned int i = 0; i < fields; ++i) {
					if (r[i]) {
						row[i] = std::string(r[i]);
					}
				}
				rows.push_back(std::move(row));
			}
			mysql_free_result(res);
		}
		else if (mysql_field_count(m_db.mysql) != 0) {
			const uint32 fe = mysql_errno(m_db.mysql);
			return fe ? fe : CR_SERVER_LOST;
		}
		else {
			affected = mysql_affected_rows(m_db.mysql);
		}
		return 0;
	}
};

void DBcore::UnitSuspend(bool suspended)
{
	std::scoped_lock lock(*m_mutex);
	m_unit->suspended = suspended;
}

bool DBcore::UnitOpen(std::string_view label, uint32 character_id, hs::db::UnitKind kind)
{
	using hs::db::UnitKind;
	std::scoped_lock lock(*m_mutex);
	auto& u = *m_unit;
	if (m_strict_transaction_active) {
		return false; // someone's own strict transaction outside units: leave it alone
	}
	const auto now = std::chrono::steady_clock::now();
	if (!u.open) {
		u              = hs::db::UnitState{};
		u.open         = true;
		u.kind         = kind;
		u.label        = std::string(label);
		u.thread       = std::this_thread::get_id();
		u.opened_at    = now;
		AddParticipantTo(u, character_id);
		++hs::db::Stats().opened;
		return true;
	}
	if (u.thread != std::this_thread::get_id()) {
		return false; // another thread's unit; this thread's statements stay outside it
	}
	if (u.suspended) { // inside OutsideUnit: a unit of its own; the suspended one (its segment ended) resumes after it
		auto outer   = std::make_shared<hs::db::UnitState>(std::move(u));
		u            = hs::db::UnitState{};
		u.open       = true;
		u.kind       = kind;
		u.label      = std::string(label);
		u.thread     = std::this_thread::get_id();
		u.opened_at  = now;
		u.outer      = std::move(outer);
		AddParticipantTo(u, character_id);
		++hs::db::Stats().opened;
		return true;
	}
	if (u.kind == UnitKind::CatchAll && kind == UnitKind::Action) {
		hs::db::ReportOutcome(UnitEndSegmentLocked()); // what the tick wrote so far commits on its own
		const bool suspended = u.suspended;
		u                    = hs::db::UnitState{};
		u.open               = true;
		u.kind               = UnitKind::Action;
		u.in_catch_all       = true;
		u.suspended          = suspended;
		u.label              = std::string(label);
		u.thread             = std::this_thread::get_id();
		u.opened_at          = now;
		AddParticipantTo(u, character_id);
		++hs::db::Stats().opened;
		return true;
	}
	AddParticipantTo(u, character_id);
	return false;
}

// Expects m_mutex locked. Commits or rolls back what is begun; the unit stays open, not begun, not failed.
hs::db::UnitOutcome DBcore::UnitEndSegmentLocked()
{
	auto&               u = *m_unit;
	hs::db::UnitOutcome o;
	if (!u.open) {
		return o;
	}
	o.started      = true;
	o.kind         = u.kind;
	o.begun        = u.begun;
	o.failed       = u.failed;
	o.label        = u.label;
	o.reason       = u.reason;
	o.participants = u.participants;
	o.writes       = u.writes;
	o.quest_us     = u.quest_us;
	o.attempted    = u.attempted;
	o.items        = std::move(u.items);
	o.coins        = std::move(u.coins);
	o.notes_dropped = u.notes_dropped;
	o.corpse_owners = std::move(u.corpse_owners);
	if (u.begun) {
		bool commit = !u.failed;
		// hailstorm (W5-5c, world-ha.md 6.4): the fence, just before COMMIT, on this connection and in this
		// transaction; a failed check rolls the whole unit back
		hs::db::Fence*                fence = hs::db::CurrentFence();
		std::vector<hs::db::FenceSeq> seqs;
		if (commit && fence && (!u.participants.empty() || !u.zones.empty()) &&
		    (pStatus == Connected || m_statement_hook) && fence->On()) {
			UnitFenceConnection fc(*this);
			auto                r = hs::db::RunFence(*fence, fc, u.participants, u.full_saves, u.zones);
			o.fenced            = r.checked;
			if (!r.ok) {
				commit         = false;
				o.failed       = true;
				o.fence_failed = true;
				o.reason       = "fence: " + r.reason;
			}
			else {
				seqs = std::move(r.seqs);
			}
		}
		uint32 e = 0;
		if (pStatus == Connected || m_statement_hook) {
			e = commit ? Send("COMMIT", 6) : Send("ROLLBACK", 8);
		}
		else {
			e = CR_SERVER_GONE_ERROR; // the session and its transaction are gone: nothing committed
		}
		if (e == CR_SERVER_GONE_ERROR || e == CR_SERVER_LOST) {
			pStatus = Error;
		}
		if (commit && e != 0) {
			o.failed = true;
			o.reason = fmt::format("commit failed, error {}", e);
		}
		o.committed = commit && e == 0;
		if (o.committed && fence) {
			for (const auto& q : seqs) {
				fence->Committed(q.character_id, q.lease_token, q.unit_seq, q.save_seq);
			}
		}
		o.hold_us   = static_cast<uint64>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - u.begun_at).count());
	}
	u.begun        = false;
	u.failed       = false;
	u.reason.clear();
	u.full_saves.clear();
	u.zones.clear();
	u.items.clear();
	u.coins.clear();
	u.corpse_owners.clear();
	u.notes_dropped = 0;
	u.attempted    = false;
	u.writes       = 0;
	u.quest_us     = 0;
	u.strict_depth = 0;
	return o;
}

void DBcore::UnitEndSegment()
{
	std::scoped_lock lock(*m_mutex);
	hs::db::ReportOutcome(UnitEndSegmentLocked());
}

hs::db::UnitOutcome DBcore::UnitClose()
{
	std::scoped_lock lock(*m_mutex);
	auto& u = *m_unit;
	auto  o = UnitEndSegmentLocked();
	if (!u.open) {
		return o;
	}
	if (u.outer) { // back to the unit suspended by OutsideUnit
		auto outer = std::move(u.outer);
		u          = std::move(*outer);
		return o;
	}
	if (u.in_catch_all) { // back to the tick's catch-all
		const bool suspended = u.suspended;
		u                    = hs::db::UnitState{};
		u.open               = true;
		u.kind               = hs::db::UnitKind::CatchAll;
		u.suspended          = suspended;
		u.label              = "tick";
		u.thread             = std::this_thread::get_id();
		u.opened_at          = std::chrono::steady_clock::now();
	}
	else {
		u = hs::db::UnitState{};
	}
	return o;
}

void DBcore::TransactionBegin()
{
	if (UnitActiveHere()) { // inside a unit: the unit is the transaction (world-ha.md 6.3)
		return;
	}
	if (m_strict_transaction_active) {
		m_strict_transaction_failed = true;
		return;
	}
	QueryDatabase("START TRANSACTION");
}

MySQLRequestResult DBcore::TransactionCommit()
{
	if (UnitActiveHere()) { // the unit commits at its end; success unless it has failed already
		return m_unit->failed ? UnitRefusal("the unit failed (" + m_unit->reason + ")") : MySQLRequestResult(nullptr);
	}
	if (m_strict_transaction_active) {
		m_strict_transaction_failed = true;
		return {};
	}
	return QueryDatabase("COMMIT");
}

void DBcore::TransactionRollback()
{
	if (UnitActiveHere()) { // a rollback inside a unit fails the whole unit
		UnitFail("rollback asked for");
		return;
	}
	if (m_strict_transaction_active) {
		TransactionRollbackStrict();
		return;
	}
	QueryDatabase("ROLLBACK");
}

MySQLRequestResult DBcore::TransactionBeginStrict()
{
	if (UnitActiveHere()) { // nested in the unit: any statement error from here to its commit fails the unit
		std::scoped_lock lock(*m_mutex);
		++m_unit->strict_depth;
		return MySQLRequestResult(nullptr);
	}
	if (m_strict_transaction_active) {
		return {};
	}

	auto result = QueryDatabase("START TRANSACTION", 17, false);
	if (result.Success()) {
		m_strict_transaction_active = true;
		m_strict_transaction_failed = false;
	}
	return result;
}

MySQLRequestResult DBcore::TransactionCommitStrict()
{
	if (UnitActiveHere()) {
		std::scoped_lock lock(*m_mutex);
		if (m_unit->strict_depth > 0) {
			--m_unit->strict_depth;
		}
		return m_unit->failed ? UnitRefusal("the unit failed (" + m_unit->reason + ")") : MySQLRequestResult(nullptr);
	}
	if (!m_strict_transaction_active) {
		return {};
	}
	if (m_strict_transaction_failed) {
		TransactionRollbackStrict();
		return {};
	}

	auto result = QueryDatabase("COMMIT", 6, false);
	m_strict_transaction_active = false;
	m_strict_transaction_failed = false;
	return result;
}

void DBcore::TransactionRollbackStrict()
{
	if (UnitActiveHere()) {
		std::scoped_lock lock(*m_mutex);
		if (m_unit->strict_depth > 0) {
			--m_unit->strict_depth;
		}
		UnitFailLocked("rollback asked for");
		return;
	}
	if (!m_strict_transaction_active) {
		return;
	}

	// A failed strict statement suppresses all later statements. Temporarily
	// clear that latch so a still-live session can receive ROLLBACK.
	m_strict_transaction_failed = false;
	QueryDatabase("ROLLBACK", 8, false);
	m_strict_transaction_active = false;
	m_strict_transaction_failed = false;
}

void DBcore::TransactionFailStrict()
{
	if (UnitActiveHere()) {
		UnitFail("strict section failed");
		return;
	}
	if (m_strict_transaction_active) {
		m_strict_transaction_failed = true;
	}
}

bool DBcore::TransactionStrictFailed() const
{
	if (UnitActiveHere()) {
		return m_unit->failed;
	}
	return m_strict_transaction_active && m_strict_transaction_failed;
}

uint32 DBcore::DoEscapeString(char *tobuf, const char *frombuf, uint32 fromlen)
{
//	No good reason to lock the DB, we only need it in the first place to check char encoding.
//	LockMutex lock(&MDatabase);
	return mysql_real_escape_string(mysql, tobuf, frombuf, fromlen);
}

bool DBcore::Open(
	const char *iHost,
	const char *iUser,
	const char *iPassword,
	const char *iDatabase,
	uint32 iPort,
	uint32 *errnum,
	char *errbuf,
	bool iCompress,
	bool iSSL
)
{
	std::scoped_lock lock(*m_mutex);

	m_host = iHost;
	m_user = iUser;
	m_password = iPassword;
	m_database = iDatabase;
	pCompress = iCompress;
	pPort     = iPort;
	pSSL      = iSSL;
	return Open(errnum, errbuf);
}

bool DBcore::Open(uint32 *errnum, char *errbuf)
{
	hs::watchdog::PhaseScope db_phase(hs::watchdog::TickPhase::Db); // a connect can wait too (H5-4c)
	// Expects m_mutex to already be locked.

	if (errbuf) {
		errbuf[0] = 0;
	}

	if (GetStatus() == Connected) {
		return true;
	}
	// DBT: a session held down does not connect until its hold has passed
	if (HeldDown()) {
		if (errnum) {
			*errnum = CR_SERVER_GONE_ERROR;
		}
		if (errbuf) {
			snprintf(errbuf, MYSQL_ERRMSG_SIZE, "#%i: the DB connection is held down after a failure",
			         CR_SERVER_GONE_ERROR);
		}
		pStatus = Error;
		return false;
	}
	if (GetStatus() == Error) {
		mysql_close(mysql);       // the handle is our own block (see the constructor): not freed here
		mysql_init(mysql);        // Initialize structure again
	}
	if (m_host.empty()) {
		return false;
	}
	/*
	Added CLIENT_FOUND_ROWS flag to the connect
	otherwise DB update calls would say 0 rows affected when the value already equalled
	what the function was tring to set it to, therefore the function would think it failed
	*/
	uint32 flags = CLIENT_FOUND_ROWS;
	if (pCompress) {
		flags |= CLIENT_COMPRESS;
	}

	//todo: we need to revisit this ssl handling later
	//the whole connect code is ancient and tls is starting to come as a default requirement for many db setups
	if (pSSL) {
		flags |= CLIENT_SSL;
	}
	else {
		int off = 0;
		mysql_options(mysql, MYSQL_OPT_SSL_ENFORCE, &off);
		mysql_options(mysql, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &off);
	}
	ApplyOptions();
	++m_connect_attempts;
	if (mysql_real_connect(mysql, m_host.c_str(), m_user.c_str(), m_password.c_str(), m_database.c_str(), pPort, nullptr, flags)) {
		pStatus = Connected;
		m_hold->down_until_ms = 0; // DBT: the episode ends
		EndThreadHold();

		SetOriginHost(m_host);

		return true;
	}
	else {
		if (errnum) {
			*errnum = mysql_errno(mysql);
		}
		if (errbuf) {
			snprintf(errbuf, MYSQL_ERRMSG_SIZE, "#%i: %s", mysql_errno(mysql), mysql_error(mysql));
		}
		pStatus = Error;
		GoDownLocked(fmt::format("a connect failed (error {}: {})", mysql_errno(mysql), mysql_error(mysql)));
		return false;
	}
}

const std::string &DBcore::GetOriginHost() const
{
	return origin_host;
}

void DBcore::SetOriginHost(const std::string& originHost)
{
	DBcore::origin_host = originHost;
}

std::string DBcore::Escape(const std::string& s)
{
	const std::size_t s_len = s.length();
	std::vector<char> temp((s_len * 2) + 1, '\0');
	mysql_real_escape_string(mysql, temp.data(), s.c_str(), s_len);

	return temp.data();
}

void DBcore::SetMutex(const std::shared_ptr<Mutex>& mutex)
{
	DBcore::m_mutex = mutex;
}

DBcoreOptions DBcoreOptions::LockConnection()
{
	DBcoreOptions o;
	o.connect_timeout_s = 3;
	// 3 s, not 1 (wave 14 live run): the leader's heartbeat is an UPDATE on this session, and on a loaded host its
	// commit (sync_binlog=1, flush at commit) took 1-2 s. A 1 s read timeout dropped the session, the reconnect found
	// the lock still held by the old one ("held by another connection") and world fenced every few minutes. The fence
	// does not depend on this timeout (fence_ms, 5 s, is above it).
	o.read_timeout_s    = 3;
	o.write_timeout_s   = 3;
	o.init_command      = "SET SESSION wait_timeout = 10";
	o.retry_once        = false;
	return o;
}

DBcoreOptions DBcoreOptions::WorldMain()
{
	DBcoreOptions o;
	o.read_timeout_s  = 10;
	o.write_timeout_s = 10;
	return o;
}

DBcoreOptions DBcoreOptions::ZoneUnits()
{
	DBcoreOptions o;
	o.init_command = "SET SESSION innodb_lock_wait_timeout = 2";
	// W5-5d (world-ha.md 6.12): a DB that stops answering (frozen, paused, a lost network) fails the statement after
	// 10 s, so its unit fails and poisons, instead of the zone waiting for ever and committing after the stall
	o.connect_timeout_s = 5;
	o.read_timeout_s    = 10;
	o.write_timeout_s   = 10;
	return o;
}

DBcoreOptions DBcoreOptions::WithStrictTimeouts(DBcoreOptions base)
{
	base.connect_timeout_s = kStrictConnectS;
	base.read_timeout_s    = kStrictReadS;
	base.write_timeout_s   = kStrictWriteS;
	base.down_hold_ms      = kStrictDownHoldMs;
	return base;
}

DBcoreOptions DBcoreOptions::ZoneUnitsStrict()
{
	return WithStrictTimeouts(ZoneUnits());
}

std::optional<DBcoreOptions> DBcoreOptions::ForZoneThread(int unit_mode, bool running, const DBcoreOptions& now)
{
	DBcoreOptions want;
	if (unit_mode >= 2 && running) {
		want = ZoneUnitsStrict();
	}
	else if (unit_mode >= 1 || now.down_hold_ms) {
		want = ZoneUnits(); // below 1: a strict connection goes back to the values it had with units on
	}
	else {
		return std::nullopt;
	}
	if (now.SameAs(want)) {
		return std::nullopt;
	}
	return want;
}

std::optional<DBcoreOptions> DBcoreOptions::ForPlainSession(int unit_mode, bool running, const DBcoreOptions& now)
{
	const DBcoreOptions want = unit_mode >= 2 && running ? WithStrictTimeouts(DBcoreOptions{}) : DBcoreOptions{};
	if (now.SameAs(want)) {
		return std::nullopt;
	}
	return want;
}

void DBcore::SetOptions(const DBcoreOptions& options)
{
	std::scoped_lock lock(*m_mutex);
	m_options       = options;
	m_hold->hold_ms = options.down_hold_ms; // at once (DBT)
	if (!options.down_hold_ms) {
		m_hold->down_until_ms = 0;
	}
}

bool DBcore::Reconnect()
{
	std::scoped_lock lock(*m_mutex);
	if (!mysqlOwner || m_strict_transaction_active || m_unit->begun) {
		return false;
	}
	if (pStatus != Closed) {
		mysql_close(mysql); // the handle is our own block (see the constructor): not freed here
		mysql_init(mysql);
	}
	pStatus               = Closed;
	m_hold->down_until_ms = 0; // the owner asked for a new session now: the hold does not refuse it (DBT)
	EndThreadHold();
	return Open();
}

// Expects m_mutex to be locked and `mysql` to be a fresh handle (mysql_init): Open() calls it before each connect.
// mysql_close frees the options, and Open() re-inits the handle after an error, so they are set again every time.
void DBcore::ApplyOptions()
{
	if (m_options.connect_timeout_s) {
		unsigned int v = m_options.connect_timeout_s;
		mysql_options(mysql, MYSQL_OPT_CONNECT_TIMEOUT, &v);
	}
	if (m_options.read_timeout_s) {
		unsigned int v = m_options.read_timeout_s;
		mysql_options(mysql, MYSQL_OPT_READ_TIMEOUT, &v);
	}
	if (m_options.write_timeout_s) {
		unsigned int v = m_options.write_timeout_s;
		mysql_options(mysql, MYSQL_OPT_WRITE_TIMEOUT, &v);
	}
	if (!m_options.init_command.empty()) {
		mysql_options(mysql, MYSQL_INIT_COMMAND, m_options.init_command.c_str());
	}
}

// executes multiple statements in one query
// do not use this in application logic
// this was built and maintained for database migrations only
MySQLRequestResult DBcore::QueryDatabaseMulti(const std::string &query)
{
	hs::watchdog::PhaseScope db_phase(hs::watchdog::TickPhase::Db); // H5-4c
	SetMultiStatementsOn();

	BenchTimer timer;
	timer.reset();

	std::scoped_lock lock(*m_mutex);

	// Reconnect if we are not connected before hand.
	if (pStatus != Connected) {
		Open();
	}
	auto r = MySQLRequestResult{};

	std::string qualified;
	const std::string& sql = hs::db::QualifyTables(query, qualified) ? qualified : query;
	if (!GateAllows()) { // hailstorm (W5-1b): world's write gate
		SetMultiStatementsOff();
		return r;
	}
	int status = mysql_real_query(mysql, sql.c_str(), sql.length());

	// A failed multi-statement query has no usable result set to drain.
	if (status != 0) {
		const auto error_number = mysql_errno(mysql);
		const std::string error_message = mysql_error(mysql);

		if (error_number == CR_SERVER_GONE_ERROR) {
			pStatus = Error;
		}

		// error logging
		if (error_number > 0 && !query.empty() && error_number != 1065) {
			std::string error_raw   = fmt::format("{}", error_message);
			std::string mysql_err   = Strings::Trim(error_raw);
			std::string clean_query = Strings::Replace(query, "\n", "");
			LogMySQLError("[{}] ({}) query [{}]", mysql_err, error_number, clean_query);
		}

		r = MySQLRequestResult(
			nullptr,
			(uint32) mysql_affected_rows(mysql),
			0,
			(uint32) mysql_field_count(mysql),
			(uint32) mysql_insert_id(mysql)
		);
		r.SetErrorMessage(error_message);
		r.SetErrorNumber(error_number);

		SetMultiStatementsOff();
		return r;
	}

	int index = 0;

	// there could be a query with a semicolon in the actual data, this is best effort for
	// logging / display purposes
	// rare that we see this when this is only used in DDL statements
	auto pieces = Strings::Split(query, ";");

	// process each statement result
	do {
		MYSQL_RES *res = mysql_store_result(mysql);
		const uint32 row_count = res ? (uint32) mysql_num_rows(res) : 0;

		// QueryDatabaseMulti callers consume status and metadata only. Keep the
		// wrapper non-owning so the current result can be freed exactly once
		// before mysql_next_result advances the multi-statement protocol.
		r = MySQLRequestResult(
			nullptr,
			(uint32) mysql_affected_rows(mysql),
			row_count,
			(uint32) mysql_field_count(mysql),
			(uint32) mysql_insert_id(mysql)
		);

		if (index < pieces.size()) {
			auto piece = pieces[index];
			LogMySQLQuery(
				"{} -- ({} row{} affected) ({}s)",
				piece,
				r.RowsAffected(),
				r.RowsAffected() == 1 ? "" : "s",
				std::to_string(timer.elapsed())
			);
		}

		if (res) {
			mysql_free_result(res);
			res = nullptr;
		}

		// more results? -1 = no, >0 = error, 0 = yes (keep looping)
		if ((status = mysql_next_result(mysql)) > 0) {
			const auto error_number = mysql_errno(mysql);
			const std::string error_message = mysql_error(mysql);
			if (error_number > 0) {
				LogMySQLError("[{}] [{}]", error_number, error_message);
			}

			// error logging
			r.SetErrorMessage(error_message);
			r.SetErrorNumber(error_number);

			SetMultiStatementsOff();

			// we handle errors elsewhere
			return r;
		}

		index++;
	} while (status == 0);

	SetMultiStatementsOff();

	return r;
}

mysql::PreparedStmt DBcore::Prepare(std::string query)
{
	return mysql::PreparedStmt(*mysql, std::move(query), *m_mutex);
}

namespace hs::db {

namespace {
// Sets the options and replaces the session so the timeouts apply (the library reads them only at connect). False
// when the session could not be replaced now: a begun unit or strict transaction refused it and the old session still
// runs. A failed connect is not that: the next statement connects with the new options.
bool SetAndReconnect(DBcore& db, const DBcoreOptions& o, const ReconnectFn& reconnect)
{
	db.SetOptions(o);
	if (reconnect ? reconnect(db) : db.Reconnect()) {
		return true;
	}
	return db.GetStatus() != DBcore::Connected;
}
} // namespace

bool SyncZoneSessions(DBcore& db, DBcore& content, int unit_mode, ZoneSessionSync& st, const ReconnectFn& reconnect)
{
	const auto want = DBcoreOptions::ForZoneThread(unit_mode, st.running, db.GetOptions());
	if (!want && !st.pending) {
		return false; // already on the connection (a rules reload that keeps the mode, an unchanged tick)
	}
	const bool          was_pending = st.pending;
	const DBcoreOptions o           = want ? *want : db.GetOptions();
	// a new session gets the timeouts (and runs the init command), so a DB that stops answering fails this zone's
	// statement after the read timeout (W5-5d, DBT) instead of holding it until the DB answers. When the session
	// cannot be replaced now, at least the lock wait applies to this one, and the next tick boundary tries again.
	if (!SetAndReconnect(db, o, reconnect)) {
		if (!st.pending) {
			LogError("[units] Could not reconnect the zone connection with new options now (a unit holds a "
			         "transaction): the next tick boundary tries again");
			if (!o.init_command.empty()) {
				db.QueryDatabase(o.init_command);
			}
		}
		st.pending = true;
	}
	else {
		st.pending = false;
	}
	// content_db: sharing this session, it shares the down hold and the timeouts already, and takes the same retry
	// rule; its own session (a content server) takes the plain strict timeouts while running at 2 or more
	if (content.GetHandle() == db.GetHandle()) {
		auto shared         = o;
		shared.init_command = {};
		content.SetOptions(shared);
	}
	else if (const auto c = DBcoreOptions::ForPlainSession(unit_mode, st.running, content.GetOptions())) {
		SetAndReconnect(content, *c, reconnect);
	}
	// a retry that is still owed is not news (its error was logged once): no line each tick
	return want.has_value() || (was_pending && !st.pending);
}

PlainSync SyncPlainSessions(DBcore& host, DBcore& content, int unit_mode, const ReconnectFn& reconnect)
{
	const auto want = DBcoreOptions::ForPlainSession(unit_mode, true, host.GetOptions());
	if (!want) {
		return PlainSync::Unchanged;
	}
	bool ok = SetAndReconnect(host, *want, reconnect);
	if (content.GetHandle() == host.GetHandle()) {
		content.SetOptions(*want); // the shared session: its retry rule and down hold
	}
	else {
		ok = SetAndReconnect(content, *want, reconnect) && ok;
	}
	return ok ? PlainSync::Applied : PlainSync::Refused;
}

} // namespace hs::db
