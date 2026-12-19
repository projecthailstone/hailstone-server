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

#include "common/hs_db_unit.h"
#include "common/mysql_request_result.h"
#include "common/types.h"

#include "mysql.h"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#define CR_SERVER_GONE_ERROR    2006
#define CR_SERVER_LOST          2013

namespace mysql { class PreparedStmt; }

// MariaDB Connector/C per process and per thread (docs/server/zone-hosts.md 4.6, slice H5-3c). Before zone
// hosts every program made its connections on its main thread, and Connector/C's first mysql_init ran
// mysql_library_init implicitly. A zone host constructs its thread_local `database` and `content_db` on many zone
// threads at once, so:
//   - LibraryInit: mysql_library_init once per process (std::call_once). A program calls it before it starts any
//     thread that connects; DBcore's constructor calls it too, so no connection is ever made before it.
//   - ThreadInit: the calling thread uses the library. The first call on a thread runs mysql_thread_init and arms a
//     thread_local guard whose destructor runs mysql_thread_end when the thread ends (without it Connector/C's
//     per-thread memory leaks with every zone thread that ends). Later calls on the same thread do nothing.
//     DBcore's constructor calls it as well. A thread_local's destructor runs in the reverse order of the
//     constructors' completion, and the guard completes before any DBcore of the thread does, so a thread's
//     thread_local connections are closed before its mysql_thread_end. That covers thread_local connections only:
//     connections with static storage (the zone host's HostConnections, the global Database objects of world, ucs
//     and loginserver) are destroyed after the main thread's thread_locals. So the main thread's guard does not run
//     mysql_thread_end at all (ThreadEndsAtExit is false there): no connection ever closes after its thread's end,
//     and the process's exit frees the main thread's per-thread state.
namespace hs::db {
bool LibraryInit();
void ThreadInit();
// For tests and the crash record: how many threads ran mysql_thread_init and mysql_thread_end so far, and whether
// this thread did.
struct ThreadCounts {
	uint64 inits = 0;
	uint64 ends  = 0;
};
ThreadCounts LibraryThreads();
bool ThreadInitedHere();
// Whether the calling thread's guard runs mysql_thread_end when the thread ends: every thread but the main thread.
bool ThreadEndsAtExit();

// A connection's statement route (docs/server/hot-patch-ops.md 12.7, slice D5-13; common/database/content_reads.h):
// offered each statement QueryDatabase sends (after the table qualification, the unit's checks and the write gate,
// with the connection's mutex held). It may answer the statement itself, from another connection (a content replica,
// or a user that may read only content tables); nullopt sends it on this connection as usual. `pinned`: this
// connection is in a strict transaction or a begun unit (one holding a transaction), so the statement must stay here.
class StatementRoute {
public:
	virtual ~StatementRoute() = default;
	virtual std::optional<MySQLRequestResult> Route(std::string_view sql, bool pinned) = 0;
};
} // namespace hs::db

// Connection options (docs/server/world-ha.md 3.2, 6.3, 13; slice W5-1a). Set them before Connect: DBcore applies
// them on every connect, so a reconnect after a lost connection gets the same timeouts and the same init command
// (a SET SESSION run after connect would be lost at the first reconnect). Zero and empty are the library's defaults,
// which is how every connection runs unless its owner sets something.
struct DBcoreOptions {
	uint32      connect_timeout_s = 0;    // MYSQL_OPT_CONNECT_TIMEOUT
	uint32      read_timeout_s    = 0;    // MYSQL_OPT_READ_TIMEOUT: a query whose answer does not come fails
	uint32      write_timeout_s   = 0;    // MYSQL_OPT_WRITE_TIMEOUT
	std::string init_command;             // MYSQL_INIT_COMMAND: run by the library at each connect; a failure fails it
	bool        retry_once        = true; // a lost connection is reopened and the query sent once more
	// The down hold (zone-state.md 16.17, slice DBT): 0 is off (stock: every statement on a lost connection connects
	// again first). Otherwise, once a statement waited for an answer that did not come (lost connection after
	// kSlowFailMs or more: a timeout, not a session the server closed) or a connect failed, the session is "down" for
	// this long: its statements fail at once with error 2006 and nothing is sent or connected, then the next statement
	// connects again. Such a timed-out statement is not retried either (the retry would wait again); a fast lost
	// connection is retried as before. Shared with the connections that share the session (SetMySQL). Takes effect at
	// once (SetOptions), not at the next connect.
	uint32      down_hold_ms      = 0;

	// The presets the step 5 designs name (world-ha.md section 13). Each owner applies its own:
	//   LockConnection   world's leader lock connection (W5-1b): 3 s connect, 1 s read and write, wait_timeout 10 s
	//                    (the DB frees a frozen leader's lock), no retry (a retry would hide the lost session)
	//   WorldMain        world's main connection (W5-1b): 10 s read and write, so a hung DB is a failed query
	//   ZoneUnits        zone connections once units exist (W5-5b, H5-3c): innodb_lock_wait_timeout 2 s, so a row
	//                    lock never freezes a zone for the server's default 50 s; 5 s connect, 10 s read and write
	//                    (W5-5d), so a DB that stops answering fails the unit instead of committing after the stall
	//   ZoneUnitsStrict  a running zone's connection at Hailstorm:UnitMode 2 or more (slice DBT, zone-state.md 16.17):
	//                    ZoneUnits with WithStrictTimeouts, so a zone cut from the DB ends its tick and reaches its
	//                    owner check (S5-13) within about 3 s; its boot keeps ZoneUnits (content loads)
	static DBcoreOptions LockConnection();
	static DBcoreOptions WorldMain();
	static DBcoreOptions ZoneUnits();
	static DBcoreOptions ZoneUnitsStrict();
	// `base` with the strict timeouts (slice DBT): 2 s connect, 3 s read and write (above ZoneUnits' 2 s lock wait,
	// so a lock wait still ends in its own error 1205), the 2 s down hold. The init command and retry_once are kept.
	static DBcoreOptions WithStrictTimeouts(DBcoreOptions base);
	// The strict values, for the docs and the tests
	static constexpr uint32 kStrictConnectS  = 2;
	static constexpr uint32 kStrictReadS     = 3;
	static constexpr uint32 kStrictWriteS    = 3;
	static constexpr uint32 kStrictDownHoldMs = 2000;
	// A lost connection that took this long or more was a wait for an answer that did not come (a timeout)
	static constexpr uint32 kSlowFailMs = 1000;

	// The choices of slice DBT (zone-state.md 16.17). A zone thread's `database`: at Hailstorm:UnitMode 2 or more
	// while its zone runs, ZoneUnitsStrict; at 1 or more otherwise (a boot, no zone loaded), ZoneUnits; below 1 it is
	// left as it is, except that a strict connection goes back to ZoneUnits. nullopt: nothing to change (`now` is it).
	static std::optional<DBcoreOptions> ForZoneThread(int unit_mode, bool running, const DBcoreOptions& now);
	// A session without units (a zone thread's separate content session, the host's sessions): the strict timeouts at
	// 2 or more while running, else the library's defaults (as before DBT). nullopt: `now` is it.
	static std::optional<DBcoreOptions> ForPlainSession(int unit_mode, bool running, const DBcoreOptions& now);

	// Same timeouts, init command, retry and hold
	bool SameAs(const DBcoreOptions& o) const
	{
		return connect_timeout_s == o.connect_timeout_s && read_timeout_s == o.read_timeout_s &&
		       write_timeout_s == o.write_timeout_s && init_command == o.init_command && retry_once == o.retry_once &&
		       down_hold_ms == o.down_hold_ms;
	}
};

class DBcore
{
public:
	enum eStatus {
		Closed, Connected, Error
	};

	using Mutex = std::recursive_mutex;

	DBcore();
	~DBcore();
	eStatus GetStatus() { return pStatus; }
	MySQLRequestResult QueryDatabase(const char *query, uint32 querylen, bool retryOnFailureOnce = true);
	MySQLRequestResult QueryDatabase(const std::string& query, bool retryOnFailureOnce = true);
	MySQLRequestResult QueryDatabaseMulti(const std::string &query);
	void TransactionBegin();
	MySQLRequestResult TransactionCommit();
	void TransactionRollback();
	MySQLRequestResult TransactionBeginStrict();
	MySQLRequestResult TransactionCommitStrict();
	void TransactionRollbackStrict();
	void TransactionFailStrict();
	bool TransactionStrictFailed() const;
	std::string Escape(const std::string& s);
	uint32 DoEscapeString(char *tobuf, const char *frombuf, uint32 fromlen);
	void ping();

	const std::string& GetOriginHost() const;
	void SetOriginHost(const std::string& origin_host);

	bool DoesTableExist(const std::string& table_name);

	void SetMySQL(const DBcore& o)
	{
		if (mysqlOwner && mysql != o.mysql) { // our own, never-used handle: release it instead of leaking it
			mysql_close(mysql);
			delete mysql;
		}
		mysql      = o.mysql;
		mysqlOwner = false;
		pStatus    = o.pStatus; // a strict transaction refuses to run on a connection that is not marked connected
		m_unit     = o.m_unit;  // one session, one unit (W5-5b)
		m_hold     = o.m_hold;  // one session, one down hold (DBT): the sharer's statements fail at once too
	}
	void SetMutex(const std::shared_ptr<Mutex>& mutex);

	// Takes effect at the next connect (Connect, or the reconnect after a lost connection), except retry_once, which
	// takes effect at once. Not for a connection shared through SetMySQL: the options belong to the owner.
	void SetOptions(const DBcoreOptions& options);
	const DBcoreOptions& GetOptions() const { return m_options; }
	// Closes an open session and connects again, so options set since the connect (SetOptions) apply to it now: the
	// library reads the read and write timeouts only at connect. Only the session's owner, and only between
	// statements: refused (false, the session left as it is) inside a strict transaction or a begun unit. Anything
	// the old session held (SET SESSION, prepared statements) is gone. True when connected afterwards.
	bool Reconnect();

	// The write gate (docs/server/world-ha.md 3.3, slice W5-1b): when set, it is asked before every statement on
	// every DBcore connection of the process (QueryDatabase, its reconnect-and-retry, QueryDatabaseMulti, prepared
	// statements). False refuses the statement: it is not sent and the call fails as a query error would. World sets
	// it to the leader deadline's check, which fences (exit 75) once no leader ping has succeeded for fence_ms; no
	// other process sets it. A plain function pointer, read with one atomic load per statement.
	using QueryGate = bool (*)();
	static void SetQueryGate(QueryGate gate);
	static bool GateAllows();

	// Units (docs/server/world-ha.md 6, slice W5-5b; common/hs_db_unit.h). Use hs::db::UnitScope rather than these.
	// UnitOpen returns true when it opened a unit (or turned the catch-all into an action unit); false when it joined
	// one already open (the participant is added) or this connection is in a strict transaction outside any unit.
	bool UnitOpen(std::string_view label, uint32 character_id, hs::db::UnitKind kind);
	// Commits (or, failed, rolls back) what the unit wrote and closes it; an action opened inside the catch-all hands
	// the connection back to the catch-all. Only for the opener. The outcome is not logged here (UnitScope does).
	hs::db::UnitOutcome UnitClose();
	// Ends the current segment (commit or rollback) and keeps the unit open, not begun: the catch-all's boundary and
	// OutsideUnit. Logged and counted through hs::db::ReportOutcome.
	void UnitEndSegment();
	void UnitAddParticipant(uint32 character_id);
	void UnitMarkFullSave(uint32 character_id); // also a participant (W5-5c)
	void UnitAddZone(uint32 zone_id, uint32 instance_id); // a zone participant (zone-state.md 9.2)
	// W5-5d: refuse the character's writes in this unit (it leaves the participants); the poison audit's notes
	void UnitRefuse(uint32 character_id);
	void UnitNoteItem(const hs::db::ItemNote& note);
	void UnitNoteCoin(const hs::db::CoinNote& note);
	void UnitNoteCorpse(uint32 owner_character_id); // a player corpse written in this segment (W5-5d)
	void UnitFail(std::string_view reason);
	void UnitSuspend(bool suspended);
	// True when a unit is open on this connection for the calling thread and not suspended.
	bool UnitActiveHere() const;
	hs::db::UnitState& Unit() { return *m_unit; }

	// Tests only: statements go to the hook instead of the server. It returns the error number (0: success, with no
	// result set). The connection counts as connected while a hook is set.
	using StatementHook = std::function<uint32(std::string_view sql)>;
	void SetStatementHookForTest(StatementHook hook) { m_statement_hook = std::move(hook); }
	// Tests only, with the statement hook: what the fence's statements (W5-5c) get back when the statement hook
	// answered 0. Without it an UPDATE changes one row and a SELECT returns none.
	struct TestAnswer {
		uint64                             affected = 1;
		std::vector<hs::db::FenceRow>      rows;
	};
	using AnswerHook = std::function<TestAnswer(std::string_view sql)>;
	void SetAnswerHookForTest(AnswerHook hook) { m_answer_hook = std::move(hook); }

	// D5-13: the statement route (above); set before the connection is shared between threads, or null.
	void SetRoute(std::shared_ptr<hs::db::StatementRoute> route) { m_route = std::move(route); }
	const std::shared_ptr<hs::db::StatementRoute>& GetRoute() const { return m_route; }
	// D5-13: false leaves a failed statement's "MySQL Error" line out (the content reader: its route reports refusals
	// and failures itself, once per query shape)
	void SetLogErrors(bool on) { m_log_errors = on; }

	// DBT, the down hold (DBcoreOptions::down_hold_ms): whether the session is held down now, and how many times it
	// went down (each episode logs one warning). The clock is the steady clock in ms; tests may set their own.
	bool HeldDown() const;
	uint64 DownEpisodes() const { return m_hold->episodes; }
	// Connect attempts that reached the library (mysql_real_connect), for tests: a held connection makes none
	uint64 ConnectAttempts() const { return m_connect_attempts; }
	using Clock = std::function<uint64()>;
	void SetClockForTest(Clock clock) { m_clock = std::move(clock); }
	// The thread's server holds (DBT review): a session with the hold on that goes down also holds, on the calling
	// thread, every other session with the hold on to the same DB server (host and port): a zone thread's own
	// session, its content session and the host's sessions it uses (pings, log writes), so one tick pays one timeout
	// to that server, not one per session. An answer or a connect to that server on this thread ends it. Tests clear
	// the thread's holds between cases (their clocks are not one steady clock).
	static void ClearThreadHoldsForTest();
	// Tests: mark the session connected or not (a scripted session has no server)
	void SetStatusForTest(eStatus status) { pStatus = status; }

	// The library handle, for tests: its address never changes, reconnects included.
	const MYSQL* GetHandle() const { return mysql; }

	// only safe on connections shared with other threads if results buffered
	// unsafe to use off main thread due to internal server logging
	// throws std::runtime_error on failure
	mysql::PreparedStmt Prepare(std::string query);

protected:
	bool Open(
		const char *iHost,
		const char *iUser,
		const char *iPassword,
		const char *iDatabase,
		uint32 iPort,
		uint32 *errnum = 0,
		char *errbuf = 0,
		bool iCompress = false,
		bool iSSL = false
	);

private:
	bool Open(uint32 *errnum = nullptr, char *errbuf = nullptr);

	MYSQL*  mysql = nullptr;
	bool    mysqlOwner = true;
	eStatus pStatus = Closed;
	bool    m_strict_transaction_active = false;
	bool    m_strict_transaction_failed = false;

	std::shared_ptr<Mutex> m_mutex;
	DBcoreOptions          m_options;

	std::shared_ptr<hs::db::UnitState> m_unit = std::make_shared<hs::db::UnitState>();
	StatementHook                      m_statement_hook;
	AnswerHook                         m_answer_hook;
	std::shared_ptr<hs::db::StatementRoute> m_route;
	bool                                    m_log_errors = true;

	// DBT: the session's down hold, shared with the connections that share the session (SetMySQL)
	struct SessionHold {
		std::atomic<uint32> hold_ms{0}; // read without the session's mutex by a statement that waits for it
		uint64 down_until_ms = 0; // 0: not down
		uint64 episodes      = 0;
	};
	std::shared_ptr<SessionHold> m_hold = std::make_shared<SessionHold>();
	bool                         m_last_send_held = false; // the last Send was refused by the hold (its error text)
	bool                         m_last_send_slow = false; // the last Send failed on a lost connection after a wait
	uint64                       m_connect_attempts = 0;
	Clock                        m_clock;
	uint64 NowMs() const;
	// Expects m_mutex locked: the session goes down for the hold (when on), and the thread's hold of its server;
	// logs the episode's first line
	void GoDownLocked(std::string_view why);
	// The thread's hold of this session's server (DBT review): held now; and ended (an answer, a connect)
	bool ThreadHeld(uint64 now) const;
	void EndThreadHold() const;
	std::string ServerKey() const;
	MySQLRequestResult HeldResult() const;

	class UnitFenceConnection; // the fence's statements on this connection, in the unit's transaction (W5-5c)
	friend class UnitFenceConnection;

	// Sends one statement; returns the error number, 0 on success. Expects m_mutex locked.
	uint32 Send(const char* query, uint32 len);
	std::string LastErrorText(uint32 error_number) const;
	bool UnitBeginLocked();
	void UnitFailLocked(std::string_view reason);
	hs::db::UnitOutcome UnitEndSegmentLocked();
	MySQLRequestResult UnitRefusal(const std::string& why) const;

	void ApplyOptions();

	std::string origin_host;

	std::string m_host;
	std::string m_user;
	std::string m_password;
	std::string m_database;
	bool   pCompress = false;
	uint32 pPort = 0;
	bool   pSSL = false;

	// allows multiple queries to be executed within the same query
	// do not use this under normal operation
	// we use this during database migrations only currently
	void SetMultiStatementsOn()
	{
		mysql_set_server_option(mysql, MYSQL_OPTION_MULTI_STATEMENTS_ON);
	}

	// disables multiple statements to be executed in one query
	void SetMultiStatementsOff()
	{
		mysql_set_server_option(mysql, MYSQL_OPTION_MULTI_STATEMENTS_OFF);
	}
};

namespace hs::db {

// Slice DBT (zone-state.md 16.17): the options of a zone thread's connections and of the host's, kept here (not in
// zone/) so the tests reach them. `reconnect` replaces DBcore::Reconnect for tests (empty: Reconnect).
using ReconnectFn = std::function<bool(DBcore&)>;

// A zone thread's state for SyncZoneSessions: whether its zone runs, and whether a reconnect is still owed (a begun
// unit refused it; the next tick boundary tries again).
struct ZoneSessionSync {
	bool running = false;
	bool pending = false;
};

// The zone thread's `db` (and `content`, the same session or a content server's) take the options of
// DBcoreOptions::ForZoneThread / ForPlainSession for `unit_mode` and st.running, with a reconnect. True when it
// applied new options now, or an owed reconnect now succeeded; false otherwise (nothing owed, or still owed).
bool SyncZoneSessions(DBcore& db, DBcore& content, int unit_mode, ZoneSessionSync& st, const ReconnectFn& reconnect = {});

// The host's sessions (`content` the same session or a content server's): DBcoreOptions::ForPlainSession for a
// running host. Refused: an owner could not replace a session now (a strict transaction): its options are set and
// apply at its next connect.
enum class PlainSync { Unchanged, Applied, Refused };
PlainSync SyncPlainSessions(DBcore& host, DBcore& content, int unit_mode, const ReconnectFn& reconnect = {});

} // namespace hs::db
