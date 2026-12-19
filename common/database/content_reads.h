#pragma once

// Content reads through a content-only user or a replica (docs/server/hot-patch-ops.md 12.7, slice D5-13).
//
// A zone reads content through content_db. With hailstorm.json
//
//   {"database": {"content_reads": {"mode": "check" | "replica", "credentials_file": "content-reads.json",
//                                   "gtid_wait_ms": 5000, "gtid_poll_ms": 20}}}
//
// the zone opens a second connection, the content reader, with the user, host and port of the credentials file, and
// routes content_db's plain reads to it (a Router, the DBcore statement route). Everything else stays on content_db's
// own connection (the primary): writes, DDL, locking reads, reads inside a transaction or a unit, SHOW and
// information_schema (both answer by the user's privileges, so the reader's view would be silently short), and reads
// tied to the session (user and system variables, LAST_INSERT_ID(), GET_LOCK(), ...).
//
//   check    the reader is a user that may SELECT only the content tables (ReaderTables(); made by
//            utils/db/d5_13_content_user.sh), on the primary. Every read it refuses is a content_db read of a table
//            that is not content: logged ("Content reads: REFUSED"), once per query shape with counts, and run on the
//            primary, so the zone plays on. A read that must stay on the primary anyway (in a transaction or a begun
//            unit) is checked with an EXPLAIN on the reader, so the check sees those tables too. Writes through content_db are logged too ("Content reads: write"). The
//            live check passes when the zones log no REFUSED line (or each one is fixed).
//   replica  the reader is the same content-only user on a replica of the primary. A publish's re-read waits until
//            the replica has the publish's commit (RereadGate below): the position (GTID) comes in
//            ServerOP_HsContentInvalidate, or is read from the primary when the message carries none; the zone polls
//            MASTER_GTID_WAIT(pos, 0) each gtid_poll_ms without stopping its tick, and after gtid_wait_ms re-reads from
//            the primary instead, and keeps every content read on the primary until the replica has caught up (the
//            hold, which a content feed notice sets too). A refused read, or any reader error, runs on the primary; a
//            lost reader is reopened by the Router's own thread, never by the zone's.
//
// HS_CONTENT_READS=<the block as JSON> replaces hailstorm.json's block for one process (the live tests start single
// zones with it), logged as a warning.
//
// The credentials file (mode 0600, written by utils/db/d5_13_content_user.sh; relative to the server folder):
//   {"user": "hs_content_ro", "password": "...", "host": "db", "port": 3306, "database": "peq"}
// host, port and database default to the content database's (eqemu_config.json content_database, else database).
// The password is never logged.
//
// Pure parts (settings, statement checks, the wait's steps, the grant SQL) are unit tested in
// tests/content_reads_test.h, the Router through DBcore's test hooks.

#include "common/dbcore.h"

#include <atomic>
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

namespace Json { class Value; }
class EQEmuConfig;

namespace hs::db::content_reads {

constexpr const char* kSettingsEnv = "HS_CONTENT_READS";

enum class Mode { Off, Check, Replica };
const char* ModeName(Mode mode);

struct Settings {
	Mode        mode             = Mode::Off;
	std::string credentials_file = "content-reads.json";
	uint32_t    gtid_wait_ms     = 5000; // then the re-read uses the primary (100 to 60000)
	uint32_t    gtid_poll_ms     = 20;   // between two MASTER_GTID_WAIT(pos, 0) of one wait (1 to 1000)
};
// Reads the database.content_reads block (null or missing: Off). A bad key is named in `problems` and keeps its
// default; an unknown mode is a problem and leaves the mode Off.
void ParseSettings(const Json::Value& block, Settings& out, std::vector<std::string>& problems);

struct Credentials {
	std::string user;
	std::string password;
	std::string host;     // empty: the content database's
	uint32_t    port = 0; // 0: the content database's
	std::string database; // empty: the content database's
};
bool ParseCredentials(const std::string& json_text, Credentials& out, std::string& error);
// False with `error` empty when the file does not exist.
bool LoadCredentials(const std::string& path, Credentials& out, std::string& error);

// --- Statements ---

// A plain read the reader may answer: a SELECT (or WITH, or a parenthesized SELECT) that ClassifyStatement calls a
// read (no locking clause), names no information_schema, and uses nothing tied to the session ('@' anywhere, so user
// and system variables; LAST_INSERT_ID, FOUND_ROWS, ROW_COUNT, GET_LOCK and the other lock functions,
// CONNECTION_ID, sequence functions, MASTER_GTID_WAIT, INTO OUTFILE/DUMPFILE). Case and comments ignored.
bool ReaderEligible(std::string_view sql);
// What a statement does to the session's transaction: Begin (START TRANSACTION, BEGIN, SET autocommit = 0), End
// (COMMIT, ROLLBACK but not ROLLBACK TO a savepoint, SET autocommit = 1, any DDL: it commits), or None.
enum class Txn { None, Begin, End };
Txn TransactionEffect(std::string_view sql);
// The server refused the statement for the user's privileges or its read-only state (1044, 1045, 1142, 1143, 1227,
// 1290, 1370, 1792).
bool IsRefusal(uint32_t error_number);
// A client-side connection error (2000-2999): the reader is left alone for a while.
bool IsConnectionError(uint32_t error_number);
// The statement with its literals as '?' (quoted strings, numbers; a list of them as one '?'), whitespace collapsed,
// cut to `max` bytes: one log line per shape, not per query.
std::string QueryShape(std::string_view sql, size_t max = 240);

// --- The content reader's grants ---

// The tables the content reader may SELECT, sorted: DatabaseSchema::GetContentTables(), Hailstorm's content tables
// (docs/server/databases.md: quest_scripts, the quest data tables, hs_quest_published, the client policy, the
// fellowship kit tables, the change sets, the content journal, hs_content_holds) and bot_spells_entries (static bot
// spell lists that zone/bot_database.cpp reads through content_db). A table the check finds refused is either read
// through `database` instead or added here.
const std::vector<std::string>& ReaderTables();
// "GRANT SELECT ON `schema`.`t` TO <account>;" for each ReaderTables() entry in `existing` (MariaDB refuses a SELECT
// grant on a table that does not exist), then "-- not granted (missing): t" for the others. `account` is already
// quoted ('user'@'host', db_grants' Account()).
std::vector<std::string> ReaderGrantSql(
	std::string_view account, std::string_view schema, const std::vector<std::string>& existing
);

// --- The GTID wait (pure steps) ---

enum class Probe { Reached, NotYet, Failed };
// MASTER_GTID_WAIT's answer as text: "0" reached, "-1" not yet, anything else (NULL: not a replica, an error) failed.
Probe ProbeFromAnswer(const char* value);

enum class Decision { Wait, Run, RunOnPrimary };
struct WaitState {
	uint64_t started_ms   = 0;
	uint64_t next_poll_ms = 0;
	uint32_t polls        = 0;
};
// One step of a wait for `pos` (not empty): polls when due (the first call polls at once); Reached runs on the
// reader, Failed runs on the primary, NotYet waits until gtid_wait_ms has passed since started_ms and then runs on the
// primary.
Decision Step(
	WaitState& state, const Settings& settings, const std::string& pos, uint64_t now_ms,
	const std::function<Probe(const std::string&)>& probe
);

// --- The route ---

// Makes the statements on the calling thread go to the primary while it lives (a re-read after a timed-out wait).
class PrimaryScope {
public:
	PrimaryScope();
	~PrimaryScope();
	PrimaryScope(const PrimaryScope&)            = delete;
	PrimaryScope& operator=(const PrimaryScope&) = delete;
	static bool Active();
};

class Router : public hs::db::StatementRoute {
public:
	using Clock = std::function<uint64_t()>; // milliseconds, any steady clock
	// Opens a new reader (blocking: connect and check), or null. Called only on the Router's reconnect thread.
	using ReaderFactory = std::function<std::unique_ptr<DBcore>()>;
	using ProbeHook     = std::function<Probe(const std::string& pos)>;

	// `reader` may be null (not connected at start): with a `factory` the reconnect thread opens one. Without a
	// factory (tests) a reader that lost its connection is used again after kDownMs.
	Router(Mode mode, Settings settings, std::unique_ptr<DBcore> reader, Clock clock = {}, ReaderFactory factory = {});
	~Router() override;
	Router(const Router&)            = delete;
	Router& operator=(const Router&) = delete;

	std::optional<MySQLRequestResult> Route(std::string_view sql, bool pinned) override;

	Mode            GetMode() const { return m_mode; }
	const Settings& GetSettings() const { return m_settings; }

	// SELECT MASTER_GTID_WAIT('<pos>', 0) on the reader; Failed while the reader is down.
	Probe ProbeGtid(const std::string& pos);
	void  SetProbeForTest(ProbeHook hook) { m_probe_hook = std::move(hook); }

	// The hold (replica mode): every read goes to the primary until the reader has reached `pos` (merged with any
	// position already held). Set when a re-read could not wait for the replica (it timed out, or the reader failed),
	// and when a content feed notice arrives: what the zone loads afterwards, now or lazily (an NPC type retired from
	// the cache is read at its next spawn), must not come from a replica that lacks the change. An empty or invalid
	// position holds nothing.
	void HoldPrimaryUntil(const std::string& pos, uint64_t now_ms, std::string_view why);
	bool Holding() const { return m_holding.load(std::memory_order_acquire); }
	// The reader has reached `pos` (a wait answered Reached): ends a hold whose position `pos` covers.
	void Reached(const std::string& pos, uint64_t now_ms);
	std::string HeldPosition() const;
	// From the zone's tick: polls the held position every gtid_poll_ms (every second while the reader is down) and
	// ends the hold once the reader has it; logs a warning once when a hold lasts past gtid_wait_ms.
	void Tick(uint64_t now_ms);

	bool ReaderUp() const;

	struct Counters {
		uint64_t routed  = 0; // answered by the reader
		uint64_t refused = 0; // refused by the reader, then run on the primary (pinned reads checked with EXPLAIN too)
		uint64_t failed  = 0; // other reader errors, then run on the primary
		uint64_t writes  = 0; // writes seen (check mode logs them)
		uint64_t held    = 0; // reads sent to the primary by the hold
	};
	Counters GetCounters() const;
	// The distinct refused query shapes and their counts (the check's list).
	std::map<std::string, uint64_t> RefusedShapes() const;

	static constexpr uint64_t kDownMs          = 5000;  // without a factory: a lost reader is left alone this long
	static constexpr uint64_t kReconnectMinMs  = 1000;  // the reconnect thread's first wait after a failed connect
	static constexpr uint64_t kReconnectMaxMs  = 30000; // doubling up to this
	static constexpr uint64_t kHoldDownPollMs  = 1000;  // a hold's poll while the reader is down

	// The reader connection's settings (AttachFromConfig): short timeouts, so a replica that does not answer costs the
	// zone's thread at most about two seconds once, after which the reader is down and the reconnect thread (not the
	// zone) waits on it; no retry on a lost connection; MariaDB's max_statement_time bounds a statement the server
	// holds (a metadata lock while it replicates DDL).
	static DBcoreOptions ReaderOptions();

private:
	struct ShapeLog {
		std::map<std::string, uint64_t> counts;
		uint64_t                        dropped = 0; // shapes past kMaxShapes, counted only
	};
	static constexpr size_t kMaxShapes = 1000;
	// Counts the statement's shape; true when it should be logged (its 1st, 10th, 100th ... time).
	bool Note(ShapeLog& log, std::string_view sql, uint64_t* count);
	uint64_t Now() const;
	std::shared_ptr<DBcore> Reader(uint64_t now) const; // null while down
	void MarkDown(uint64_t now, const std::string& why);
	// check mode, a read that must stay on the primary: EXPLAIN it on the reader, for the privilege check only
	void DryRun(std::string_view sql, uint64_t now);
	void Reconnect();

	Mode          m_mode;
	Settings      m_settings;
	Clock         m_clock;
	ReaderFactory m_factory;
	ProbeHook     m_probe_hook;

	mutable std::mutex      m_reader_mutex; // m_reader
	std::shared_ptr<DBcore> m_reader;
	std::atomic<bool>       m_reader_up{false};
	std::atomic<uint64_t>   m_down_until_ms{0}; // without a factory

	bool m_txn = false; // the owner's session is in a transaction (Route runs under its mutex)

	// the hold
	std::atomic<bool> m_holding{false};
	std::string       m_hold_pos;      // under m_mutex
	uint64_t          m_hold_since_ms  = 0;
	uint64_t          m_hold_next_poll = 0;
	bool              m_hold_warned    = false;

	mutable std::mutex m_mutex; // the counters, shape logs and the hold's position
	Counters           m_counters;
	ShapeLog           m_refused;
	ShapeLog           m_writes;
	ShapeLog           m_errors;

	// the reconnect thread (only with a factory)
	std::mutex              m_thread_mutex;
	std::condition_variable m_thread_cv;
	bool                    m_stop = false;
	std::thread             m_thread;
};

// The route on `db`, if it is a content reads router.
std::shared_ptr<Router> RouterFor(const DBcore& db);

// A zone's content_db: reads database.content_reads (EQEmuConfig::HailstormContentReads), loads the credentials,
// connects the reader and sets the route. Mode off: nothing. A problem is logged and leaves the zone on the primary
// (never a reason not to start); a reader that cannot connect now is opened by the Router's reconnect thread.
void AttachFromConfig(DBcore& content_db, const EQEmuConfig& config, const std::string& server_dir);

// The primary's @@global.gtid_binlog_pos, read on `db` with the route bypassed; "" when none (no binary log) or on
// an error.
std::string PrimaryPosition(DBcore& db);

// A content feed notice (ServerOP_HailstoneContentVersion) arrived: in replica mode, hold content_db's reads on the
// primary until the replica has the primary's position now (at or after the commit the notice is about, since world
// sends it after that commit). The feed's reloads (skill caps, zone list, base data, the domain hooks) then read the
// change, whenever the registry runs them. Nothing in the other modes.
void HoldForFeedNotice(DBcore& db, uint64_t now_ms);

// The zone's tick: the hold's poll (Router::Tick), when content_db has a router.
void Tick(DBcore& db, uint64_t now_ms);

// --- The zone's re-read gate ---

// Decides when a publish's content re-read (ServerOP_HsContentInvalidate) may run, and on which connection. Only in
// replica mode does it wait; otherwise Check always answers Run.
class RereadGate {
public:
	// `db`: the connection the re-read uses (content_db); `pos`: the position the held messages carried;
	// `new_incomplete`: messages that carried no position arrived since the last Check. Then the primary's
	// @@global.gtid_binlog_pos is read and merged in, which is at or after those publishes' commits, since their
	// messages come after them (read again for each such arrival, so a later publish's commit is waited for too). A
	// wait that starts with no position at all reads it too. Messages that arrive during a wait are waited for
	// together, and so is a hold's position (a feed notice's, read later than the publish's commit): the re-read runs
	// on the replica only once the hold is over too. When the answer is RunOnPrimary the router holds content_db on the primary until the replica has the
	// position (Router::HoldPrimaryUntil), so what the re-read leaves to be loaded later is read fresh too.
	Decision Check(DBcore& db, std::string_view pos, bool new_incomplete, uint64_t now_ms);
	// After the re-read: one log line with how it was served and, for `version` > 0, the content version the
	// connection that served it shows (hs_content_meta), with a warning when that is below `version`.
	void Done(DBcore& db, Decision how, uint32_t version, uint64_t now_ms);

private:
	bool        m_active = false;
	std::string m_pos;
	WaitState   m_state;
	// the last finished wait, for Done
	uint64_t    m_waited_ms = 0;
	uint32_t    m_polls     = 0;
	std::string m_waited_pos;
};

} // namespace hs::db::content_reads
