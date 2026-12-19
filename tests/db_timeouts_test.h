#pragma once

// Slice DBT (docs/server/zone-state.md 16.17; step5-plan.md section 4, owner answer 2026-12-15 after wave 10):
// strict DB timeouts on a running zone's connections at Hailstorm:UnitMode 2 or more, so a zone cut from the DB ends
// its tick and reaches its owner check (S5-13b) within about 3 s.
//
// DbTimeoutsTest: the presets and the choice of options by unit mode and phase (DBcoreOptions::ForZoneThread,
// ForPlainSession), and the down hold on a scripted connection (DBcore::SetStatementHookForTest) with a test clock:
// a timed-out statement is not retried and takes the session down, its later statements fail at once without being
// sent, a tick of many statements costs one timeout, the hold ends after its time and at the next answer, a fast lost
// connection is retried as before, the hold off is stock, a session shared through SetMySQL shares the hold, a unit
// whose statement timed out fails; and against a refused local port (no DB): a failed connect holds the session down,
// held statements make no connect attempt, Reconnect is not refused by the hold. After the review: the thread's hold of a
// DB server (one timeout per tick across a zone thread's sessions and the host's, a session another thread holds is
// not waited for, other servers and hold-off sessions untouched), and the zone side's choices run on scripted sessions
// (hs::db::SyncZoneSessions: boot, running, ended at modes 0/1/2, an owed reconnect, a shared or separate content
// session; hs::db::SyncPlainSessions: the host's sessions at a mode change, a refused replacement).

#include "common/database.h"
#include "common/dbcore.h"
#include "common/hs_db_unit.h"
#include "cppunit/cpptest.h"

#include <chrono>
#include <cstdint>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class DbTimeoutsTest : public Test::Suite {
public:
	DbTimeoutsTest()
	{
		TEST_ADD(DbTimeoutsTest::PresetsTest);
		TEST_ADD(DbTimeoutsTest::ChooseZoneThreadTest);
		TEST_ADD(DbTimeoutsTest::ChoosePlainSessionTest);
		TEST_ADD(DbTimeoutsTest::TimedOutHoldsDownTest);
		TEST_ADD(DbTimeoutsTest::TickBudgetTest);
		TEST_ADD(DbTimeoutsTest::FastLostRetriedTest);
		TEST_ADD(DbTimeoutsTest::HoldOffIsStockTest);
		TEST_ADD(DbTimeoutsTest::SharedSessionTest);
		TEST_ADD(DbTimeoutsTest::UnitFailsTest);
		TEST_ADD(DbTimeoutsTest::OptionsOffClearsHoldTest);
		TEST_ADD(DbTimeoutsTest::ConnectRefusedTest);
		TEST_ADD(DbTimeoutsTest::ThreadHoldAcrossSessionsTest);
		TEST_ADD(DbTimeoutsTest::ThreadHoldOtherServerTest);
		TEST_ADD(DbTimeoutsTest::ThreadHoldBusySessionTest);
		TEST_ADD(DbTimeoutsTest::SyncZoneSessionsPhaseTest);
		TEST_ADD(DbTimeoutsTest::SyncZoneSessionsPendingTest);
		TEST_ADD(DbTimeoutsTest::SyncZoneSessionsContentTest);
		TEST_ADD(DbTimeoutsTest::SyncPlainSessionsTest);
	}

protected:
	// each case starts with no thread hold (their clocks differ; in a process the steady clock only goes forward)
	void setup() override { DBcore::ClearThreadHoldsForTest(); }

private:
	// Statements go to `sent`; while `cut` the hook "waits" `cut_wait_ms` on the test clock and answers `cut_error`.
	struct Fake : DBcore {
		std::vector<std::string> sent;
		uint64_t*                clock       = nullptr;
		bool                     cut         = false;
		uint64_t                 cut_wait_ms = 3000;
		uint32                   cut_error   = CR_SERVER_LOST;
		int                      fail_once   = 0; // the next N statements fail fast with 2013
		explicit Fake(uint64_t* c) : clock(c)
		{
			SetClockForTest([this] { return *clock; });
			SetStatementHookForTest([this](std::string_view q) -> uint32 {
				sent.emplace_back(q);
				if (fail_once > 0) {
					--fail_once;
					return CR_SERVER_LOST;
				}
				if (cut) {
					*clock += cut_wait_ms;
					return cut_error;
				}
				return 0;
			});
		}
	};

	void PresetsTest()
	{
		const auto s = DBcoreOptions::ZoneUnitsStrict();
		TEST_ASSERT(s.connect_timeout_s == 2);
		TEST_ASSERT(s.read_timeout_s == 3 && s.write_timeout_s == 3);
		TEST_ASSERT(s.down_hold_ms == 2000);
		TEST_ASSERT(s.retry_once); // a fast lost connection (a session the server closed) is still retried
		TEST_ASSERT_EQUALS(s.init_command, DBcoreOptions::ZoneUnits().init_command);
		// the read timeout stays above the units' 2 s lock wait, so a lock wait ends in its own 1205
		TEST_ASSERT(s.read_timeout_s > 2);
		// below 2 nothing changed: ZoneUnits keeps W5-5d's values and no hold
		const auto u = DBcoreOptions::ZoneUnits();
		TEST_ASSERT(u.connect_timeout_s == 5 && u.read_timeout_s == 10 && u.write_timeout_s == 10);
		TEST_ASSERT(u.down_hold_ms == 0);
		TEST_ASSERT(DBcoreOptions{}.down_hold_ms == 0);
		// WithStrictTimeouts keeps the base's init command and retry
		DBcoreOptions b;
		b.init_command = "SET SESSION x = 1";
		b.retry_once   = false;
		const auto w   = DBcoreOptions::WithStrictTimeouts(b);
		TEST_ASSERT_EQUALS(w.init_command, b.init_command);
		TEST_ASSERT(!w.retry_once);
		TEST_ASSERT(w.read_timeout_s == 3 && w.down_hold_ms == 2000);
		TEST_ASSERT(!w.SameAs(b));
		TEST_ASSERT(w.SameAs(DBcoreOptions::WithStrictTimeouts(b)));
	}

	void ChooseZoneThreadTest()
	{
		const DBcoreOptions none;
		const auto          units  = DBcoreOptions::ZoneUnits();
		const auto          strict = DBcoreOptions::ZoneUnitsStrict();
		using O                    = DBcoreOptions;
		// below 1: left as it is (stock), booting or running
		TEST_ASSERT(!O::ForZoneThread(0, false, none));
		TEST_ASSERT(!O::ForZoneThread(0, true, none));
		TEST_ASSERT(!O::ForZoneThread(0, true, units)); // as before DBT: units' options stay after units are off
		// a strict connection goes back to the values below 2
		auto r = O::ForZoneThread(0, true, strict);
		TEST_ASSERT(r && r->SameAs(units));
		// 1: ZoneUnits in every phase
		r = O::ForZoneThread(1, false, none);
		TEST_ASSERT(r && r->SameAs(units));
		r = O::ForZoneThread(1, true, none);
		TEST_ASSERT(r && r->SameAs(units));
		r = O::ForZoneThread(1, true, strict);
		TEST_ASSERT(r && r->SameAs(units));
		TEST_ASSERT(!O::ForZoneThread(1, true, units));
		// 2 or more: a boot keeps ZoneUnits (content loads), a running zone is strict
		r = O::ForZoneThread(2, false, none);
		TEST_ASSERT(r && r->SameAs(units));
		TEST_ASSERT(!O::ForZoneThread(2, false, units));
		r = O::ForZoneThread(2, true, units);
		TEST_ASSERT(r && r->SameAs(strict));
		TEST_ASSERT(!O::ForZoneThread(2, true, strict));
		TEST_ASSERT(!O::ForZoneThread(3, true, strict));
		// a zone that ended (no zone loaded): back to the boot values for the next boot
		r = O::ForZoneThread(2, false, strict);
		TEST_ASSERT(r && r->SameAs(units));
	}

	void ChoosePlainSessionTest()
	{
		using O = DBcoreOptions;
		const DBcoreOptions none;
		const auto          strict = O::WithStrictTimeouts(DBcoreOptions{});
		TEST_ASSERT(!O::ForPlainSession(0, true, none));
		TEST_ASSERT(!O::ForPlainSession(1, true, none));
		TEST_ASSERT(!O::ForPlainSession(2, false, none)); // a boot: the library's defaults, as before
		auto r = O::ForPlainSession(2, true, none);
		TEST_ASSERT(r && r->SameAs(strict) && r->init_command.empty());
		TEST_ASSERT(!O::ForPlainSession(2, true, strict));
		r = O::ForPlainSession(1, true, strict);
		TEST_ASSERT(r && r->SameAs(none));
		r = O::ForPlainSession(2, false, strict);
		TEST_ASSERT(r && r->SameAs(none));
	}

	// The DB stops answering: the statement times out once, is not retried, and the session is down for the hold.
	void TimedOutHoldsDownTest()
	{
		uint64_t now = 1000000;
		Fake     db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		TEST_ASSERT(db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT(!db.HeldDown());

		db.cut      = true;
		const auto r = db.QueryDatabase("SELECT 2");
		TEST_ASSERT(!r.Success());
		TEST_ASSERT_EQUALS(r.ErrorNumber(), (uint32) CR_SERVER_LOST);
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 2); // not sent again: the retry would wait again
		TEST_ASSERT(db.HeldDown());
		TEST_ASSERT_EQUALS(db.DownEpisodes(), (uint64) 1);
		TEST_ASSERT(db.GetStatus() == DBcore::Error);

		// held: fails at once (2006), nothing sent, no time passes
		const uint64_t before = now;
		const auto     h      = db.QueryDatabase("UPDATE a SET b = 1");
		TEST_ASSERT(!h.Success());
		TEST_ASSERT_EQUALS(h.ErrorNumber(), (uint32) CR_SERVER_GONE_ERROR);
		TEST_ASSERT(std::string(h.ErrorMessage()).find("held down") != std::string::npos);
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 2);
		TEST_ASSERT_EQUALS(now, before);

		// still cut after the hold: one more timeout, the same episode (one warning per episode)
		now += 2000;
		TEST_ASSERT(!db.HeldDown());
		TEST_ASSERT(!db.QueryDatabase("SELECT 3").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 3);
		TEST_ASSERT(db.HeldDown());
		TEST_ASSERT_EQUALS(db.DownEpisodes(), (uint64) 1);

		// the DB answers again after the hold: the episode ends
		db.cut = false;
		now += 2000;
		TEST_ASSERT(db.QueryDatabase("SELECT 4").Success());
		TEST_ASSERT(!db.HeldDown());
		db.cut = true;
		TEST_ASSERT(!db.QueryDatabase("SELECT 5").Success());
		TEST_ASSERT_EQUALS(db.DownEpisodes(), (uint64) 2); // a new episode
	}

	// A tick of many statements after the cut costs one read timeout, not one per statement (zone-state.md 16.16's
	// 35 s): the zone reaches its owner check within about 3 s.
	void TickBudgetTest()
	{
		uint64_t now = 5000000;
		Fake     db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		db.cut               = true;
		db.cut_wait_ms       = DBcoreOptions::kStrictReadS * 1000;
		const uint64_t start = now;
		for (int i = 0; i < 60; ++i) {
			db.QueryDatabase(i % 2 ? "UPDATE npc SET x = 1" : "SELECT 1");
		}
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1);
		TEST_ASSERT(now - start <= 3000);

		// the same tick with the hold off (ZoneUnits, below 2): every statement waits and is retried
		uint64_t t2 = 0;
		Fake     stock(&t2);
		stock.SetOptions(DBcoreOptions::ZoneUnits());
		stock.cut         = true;
		stock.cut_wait_ms = 10000;
		for (int i = 0; i < 3; ++i) {
			stock.QueryDatabase("SELECT 1");
		}
		TEST_ASSERT_EQUALS(stock.sent.size(), (size_t) 6);
		TEST_ASSERT_EQUALS(t2, (uint64_t) 60000);
		TEST_ASSERT(!stock.HeldDown());
	}

	// A lost connection that fails at once (the server closed an idle session, a DB restart) is retried as before.
	void FastLostRetriedTest()
	{
		uint64_t now = 1;
		Fake     db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		db.fail_once = 1;
		TEST_ASSERT(db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 2);
		TEST_ASSERT(!db.HeldDown());
		TEST_ASSERT_EQUALS(db.DownEpisodes(), (uint64) 0);
		// a fast failure under 1 s is not a timeout
		db.cut         = true;
		db.cut_wait_ms = DBcoreOptions::kSlowFailMs - 1;
		db.cut_error   = CR_SERVER_GONE_ERROR;
		TEST_ASSERT(!db.QueryDatabase("SELECT 2").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 4); // retried once
		TEST_ASSERT(!db.HeldDown());
		// another error (a lock wait, a duplicate key) is never a hold
		db.cut_wait_ms = 2500;
		db.cut_error   = 1205;
		TEST_ASSERT(!db.QueryDatabase("UPDATE a SET b = 1").Success());
		TEST_ASSERT(!db.HeldDown());
	}

	void HoldOffIsStockTest()
	{
		uint64_t now = 1;
		Fake     db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnits());
		db.cut = true;
		TEST_ASSERT(!db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 2); // retried after the timeout, as before DBT
		TEST_ASSERT(!db.HeldDown());
		TEST_ASSERT(!db.QueryDatabase("SELECT 2").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 4);
		TEST_ASSERT_EQUALS(db.DownEpisodes(), (uint64) 0);
	}

	// content_db shares the zone's session (no content server): the hold is the session's
	void SharedSessionTest()
	{
		uint64_t now = 1000;
		Fake     db(&now);
		Fake     content(&now);
		content.SetMySQL(db);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		TEST_ASSERT(content.GetHandle() == db.GetHandle());
		db.cut = true;
		TEST_ASSERT(!db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT(content.HeldDown());
		TEST_ASSERT(!content.QueryDatabase("SELECT * FROM spawn2").Success());
		TEST_ASSERT(content.sent.empty());
		now += 2000;
		TEST_ASSERT(!content.HeldDown());
		TEST_ASSERT(content.QueryDatabase("SELECT * FROM spawn2").Success());
		TEST_ASSERT_EQUALS(content.sent.size(), (size_t) 1);
		TEST_ASSERT(!db.HeldDown());
	}

	// A unit whose write timed out fails, and is not committed; the rollback is not sent to a held session
	void UnitFailsTest()
	{
		uint64_t now = 1000;
		Fake     db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		hs::db::UnitOutcome o;
		{
			hs::db::UnitScope u(db, "OP_Save", 7);
			TEST_ASSERT(db.QueryDatabase("UPDATE character_data SET x = 1").Success());
			db.cut = true;
			TEST_ASSERT(!db.QueryDatabase("UPDATE inventory SET charges = 1").Success());
			TEST_ASSERT(db.Unit().failed);
			TEST_ASSERT(!db.QueryDatabase("UPDATE inventory SET charges = 2").Success());
			o = u.Close();
		}
		TEST_ASSERT(o.failed && !o.committed);
		for (const auto& q : db.sent) {
			TEST_ASSERT(q != "COMMIT");
			TEST_ASSERT(q != "UPDATE inventory SET charges = 2");
		}
	}

	void OptionsOffClearsHoldTest()
	{
		uint64_t now = 1000;
		Fake     db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		db.cut = true;
		db.QueryDatabase("SELECT 1");
		TEST_ASSERT(db.HeldDown());
		db.SetOptions(DBcoreOptions::ZoneUnits()); // below 2 again: no hold
		TEST_ASSERT(!db.HeldDown());
		db.cut = false;
		TEST_ASSERT(db.QueryDatabase("SELECT 2").Success());
	}

	// No DB: the connects go to a closed local port and fail at once.
	void ConnectRefusedTest()
	{
		struct Refused : DBcore {
			bool Connect() { return Open("127.0.0.1", "nobody", "x", "", 1); }
		};
		uint64_t now = 1000;
		Refused  db;
		db.SetClockForTest([&now] { return now; });
		db.SetOptions(DBcoreOptions::WithStrictTimeouts(DBcoreOptions{}));
		TEST_ASSERT(!db.Connect());
		TEST_ASSERT_EQUALS(db.ConnectAttempts(), (uint64) 1);
		TEST_ASSERT(db.HeldDown());
		for (int i = 0; i < 20; ++i) { // held: no connect attempt, the statements fail at once
			TEST_ASSERT(!db.QueryDatabase("SELECT 1").Success());
		}
		TEST_ASSERT_EQUALS(db.ConnectAttempts(), (uint64) 1);
		now += DBcoreOptions::kStrictDownHoldMs;
		TEST_ASSERT(!db.QueryDatabase("SELECT 1").Success()); // the hold passed: one connect, which fails again
		TEST_ASSERT_EQUALS(db.ConnectAttempts(), (uint64) 2);
		TEST_ASSERT(db.HeldDown());
		TEST_ASSERT_EQUALS(db.DownEpisodes(), (uint64) 1);
		// the owner's Reconnect (new options now) is not refused by the hold
		TEST_ASSERT(!db.Reconnect());
		TEST_ASSERT_EQUALS(db.ConnectAttempts(), (uint64) 3);
		// a ping of a held session does nothing
		db.ping();
		TEST_ASSERT_EQUALS(db.ConnectAttempts(), (uint64) 3);
	}

	// The review's tick: an idle zone at UnitMode 2, cut. The 10 s pings and a log write go to the zone's session and
	// to the host's (separate sessions, one DB server). The first timeout holds the thread's other sessions to that
	// server: the tick pays one read timeout, not one per session.
	void ThreadHoldAcrossSessionsTest()
	{
		uint64_t now = 7000000;
		Fake     zone_db(&now);
		Fake     host(&now);
		Fake     host_content(&now);
		Fake     plain(&now); // a session without the hold (below 2): stock, not held by the thread's hold
		zone_db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		host.SetOptions(DBcoreOptions::WithStrictTimeouts(DBcoreOptions{}));
		host_content.SetOptions(DBcoreOptions::WithStrictTimeouts(DBcoreOptions{}));
		for (auto* f : {&zone_db, &host, &host_content, &plain}) {
			f->cut         = true;
			f->cut_wait_ms = DBcoreOptions::kStrictReadS * 1000;
		}
		plain.cut_wait_ms = 0; // answers at once (a fast lost connection), so its retry is visible and costs no time
		const uint64_t start = now;
		TEST_ASSERT(!zone_db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT(host.HeldDown() && host_content.HeldDown());
		TEST_ASSERT(!host.QueryDatabase("INSERT INTO player_event_logs VALUES (1)").Success());
		TEST_ASSERT(!host_content.QueryDatabase("SELECT body FROM quest_scripts").Success());
		TEST_ASSERT(host.sent.empty() && host_content.sent.empty());
		TEST_ASSERT_EQUALS(now - start, (uint64_t) 3000);
		// one warning: the episode is the zone session's; the host sessions were held by the thread's hold
		TEST_ASSERT_EQUALS(zone_db.DownEpisodes(), (uint64) 1);
		TEST_ASSERT_EQUALS(host.DownEpisodes(), (uint64) 0);
		// a session with the hold off is stock: sent (and retried) as before DBT
		TEST_ASSERT(!plain.HeldDown());
		TEST_ASSERT(!plain.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT_EQUALS(plain.sent.size(), (size_t) 2);

		// after the hold an answer from that server ends the thread's hold for the other sessions too
		now += DBcoreOptions::kStrictDownHoldMs;
		for (auto* f : {&zone_db, &host, &host_content}) {
			f->cut = false;
		}
		TEST_ASSERT(zone_db.QueryDatabase("SELECT 2").Success());
		TEST_ASSERT(!host.HeldDown());
		TEST_ASSERT(host.QueryDatabase("INSERT INTO logs VALUES (2)").Success());

		// a timeout on the host session first holds the zone's own session too
		host.cut = true;
		zone_db.cut = true;
		TEST_ASSERT(!host.QueryDatabase("INSERT INTO logs VALUES (3)").Success());
		const auto sent = zone_db.sent.size();
		TEST_ASSERT(!zone_db.QueryDatabase("UPDATE character_data SET x = 1").Success());
		TEST_ASSERT_EQUALS(zone_db.sent.size(), sent);
	}

	// The thread's hold is by DB server: a connect refused by another server holds nothing of this one
	void ThreadHoldOtherServerTest()
	{
		struct Refused : DBcore {
			bool Connect() { return Open("127.0.0.1", "nobody", "x", "", 1); }
		};
		uint64_t now = 9000;
		Refused  other;
		other.SetClockForTest([&now] { return now; });
		other.SetOptions(DBcoreOptions::WithStrictTimeouts(DBcoreOptions{}));
		Fake db(&now);
		db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		TEST_ASSERT(!other.Connect());
		TEST_ASSERT(other.HeldDown());
		TEST_ASSERT(!db.HeldDown());
		TEST_ASSERT(db.QueryDatabase("SELECT 1").Success());
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1);
		TEST_ASSERT(other.HeldDown()); // an answer from another server does not end this one's hold
	}

	// A session another thread is using (the host's, during that thread's own timeout) is not waited for once this
	// thread holds its server; without the thread's hold the statement waits for it as before.
	void ThreadHoldBusySessionTest()
	{
		uint64_t now = 11000;
		Fake     zone_db(&now);
		Fake     host(&now);
		auto     host_mutex = std::make_shared<DBcore::Mutex>();
		host.SetMutex(host_mutex);
		zone_db.SetOptions(DBcoreOptions::ZoneUnitsStrict());
		host.SetOptions(DBcoreOptions::WithStrictTimeouts(DBcoreOptions{}));
		zone_db.cut = true;
		TEST_ASSERT(!zone_db.QueryDatabase("SELECT 1").Success());

		std::promise<void> busy;    // the other thread holds the host's mutex
		std::promise<void> release; // the main thread's statement returned
		auto               released = release.get_future();
		std::thread        other([&] {
			std::scoped_lock hold(*host_mutex);
			busy.set_value();
			released.wait();
		});
		busy.get_future().wait();
		const auto t0 = std::chrono::steady_clock::now();
		const auto r  = host.QueryDatabase("INSERT INTO logs VALUES (1)");
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
		release.set_value();
		other.join();
		TEST_ASSERT(!r.Success());
		TEST_ASSERT_EQUALS(r.ErrorNumber(), (uint32) CR_SERVER_GONE_ERROR);
		TEST_ASSERT(host.sent.empty());
		TEST_ASSERT(ms.count() < 500);
	}

	// Scripted reconnects for hs::db::SyncZoneSessions / SyncPlainSessions: `refuse` is a begun unit (the old session
	// still runs, connected); otherwise the session reconnects
	struct Reconnects {
		int  calls  = 0;
		bool refuse = false;
		hs::db::ReconnectFn Fn()
		{
			return [this](DBcore& d) {
				++calls;
				d.SetStatusForTest(DBcore::Connected);
				return !refuse;
			};
		}
	};

	// A zone thread's life at each mode: boot (no zone loaded), running, ended (the next boot)
	void SyncZoneSessionsPhaseTest()
	{
		using O      = DBcoreOptions;
		uint64_t now = 1;
		for (int mode : {0, 1, 2}) {
			Fake db(&now);
			Fake content(&now);
			content.SetMySQL(db);
			Reconnects              rc;
			hs::db::ZoneSessionSync st;
			// boot
			const bool boot = hs::db::SyncZoneSessions(db, content, mode, st, rc.Fn());
			TEST_ASSERT_EQUALS(boot, mode >= 1);
			TEST_ASSERT(mode >= 1 ? db.GetOptions().SameAs(O::ZoneUnits()) : db.GetOptions().SameAs(O{}));
			TEST_ASSERT_EQUALS(rc.calls, mode >= 1 ? 1 : 0);
			// the same boundary again: only a comparison
			TEST_ASSERT(!hs::db::SyncZoneSessions(db, content, mode, st, rc.Fn()));
			TEST_ASSERT_EQUALS(rc.calls, mode >= 1 ? 1 : 0);
			// running: strict only at 2
			st.running       = true;
			const bool going = hs::db::SyncZoneSessions(db, content, mode, st, rc.Fn());
			TEST_ASSERT_EQUALS(going, mode >= 2);
			TEST_ASSERT(mode >= 2 ? db.GetOptions().SameAs(O::ZoneUnitsStrict()) :
			                        db.GetOptions().SameAs(mode >= 1 ? O::ZoneUnits() : O{}));
			TEST_ASSERT_EQUALS(rc.calls, mode >= 2 ? 2 : (mode >= 1 ? 1 : 0));
			TEST_ASSERT(!hs::db::SyncZoneSessions(db, content, mode, st, rc.Fn()));
			// ended: back to the boot values for the next boot
			st.running = false;
			TEST_ASSERT_EQUALS(hs::db::SyncZoneSessions(db, content, mode, st, rc.Fn()), mode >= 2);
			TEST_ASSERT(mode >= 1 ? db.GetOptions().SameAs(O::ZoneUnits()) : db.GetOptions().SameAs(O{}));
			TEST_ASSERT(!st.pending);
		}
		// a running zone at 2 whose mode goes to 0 by a rules reload: back to ZoneUnits (no hold)
		Fake db(&now);
		Fake content(&now);
		content.SetMySQL(db);
		Reconnects              rc;
		hs::db::ZoneSessionSync st;
		st.running = true;
		TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 2, st, rc.Fn()));
		TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 0, st, rc.Fn()));
		TEST_ASSERT(db.GetOptions().SameAs(O::ZoneUnits()));
		TEST_ASSERT_EQUALS(db.GetOptions().down_hold_ms, (uint32) 0);
		TEST_ASSERT(!hs::db::SyncZoneSessions(db, content, 0, st, rc.Fn()));
	}

	// A begun unit refuses the reconnect: the options are set, the lock wait goes on this session once, and the next
	// boundaries try again quietly until it succeeds (one log line, not one per tick)
	void SyncZoneSessionsPendingTest()
	{
		uint64_t now = 1;
		Fake     db(&now);
		Fake     content(&now);
		content.SetMySQL(db);
		Reconnects rc;
		rc.refuse = true;
		hs::db::ZoneSessionSync st;
		st.running = true;
		TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 2, st, rc.Fn()));
		TEST_ASSERT(st.pending);
		TEST_ASSERT(db.GetOptions().SameAs(DBcoreOptions::ZoneUnitsStrict()));
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(db.sent[0], DBcoreOptions::ZoneUnits().init_command);
		for (int i = 0; i < 5; ++i) { // still refused: retried each boundary, no news, the init command not again
			TEST_ASSERT(!hs::db::SyncZoneSessions(db, content, 2, st, rc.Fn()));
		}
		TEST_ASSERT_EQUALS(rc.calls, 6);
		TEST_ASSERT_EQUALS(db.sent.size(), (size_t) 1);
		TEST_ASSERT(st.pending);
		rc.refuse = false;
		TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 2, st, rc.Fn())); // done: one line
		TEST_ASSERT(!st.pending);
		TEST_ASSERT(!hs::db::SyncZoneSessions(db, content, 2, st, rc.Fn()));
		TEST_ASSERT_EQUALS(rc.calls, 7);
		// a reconnect that fails to connect (no DB) is not owed: the next statement connects with the new options
		Fake db2(&now);
		Fake content2(&now);
		content2.SetMySQL(db2);
		hs::db::ZoneSessionSync st2;
		st2.running = true;
		const auto down = [](DBcore& d) { d.SetStatusForTest(DBcore::Error); return false; };
		TEST_ASSERT(hs::db::SyncZoneSessions(db2, content2, 2, st2, down));
		TEST_ASSERT(!st2.pending);
	}

	// content_db: the zone's session (shared: the same options without the init command, never reconnected itself)
	// or a content server's (the plain strict timeouts while running at 2, the defaults otherwise)
	void SyncZoneSessionsContentTest()
	{
		using O      = DBcoreOptions;
		uint64_t now = 1;
		{
			Fake db(&now);
			Fake content(&now);
			content.SetMySQL(db);
			int  content_reconnects = 0;
			auto fn                 = [&](DBcore& d) {
				content_reconnects += &d == &content;
				d.SetStatusForTest(DBcore::Connected);
				return true;
			};
			hs::db::ZoneSessionSync st;
			st.running = true;
			TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 2, st, fn));
			TEST_ASSERT_EQUALS(content.GetOptions().read_timeout_s, O::kStrictReadS);
			TEST_ASSERT_EQUALS(content.GetOptions().down_hold_ms, O::kStrictDownHoldMs);
			TEST_ASSERT(content.GetOptions().init_command.empty());
			TEST_ASSERT_EQUALS(content_reconnects, 0);
		}
		{
			Fake db(&now);
			Fake content(&now); // a content server: its own session
			int  content_reconnects = 0;
			auto fn                 = [&](DBcore& d) {
				content_reconnects += &d == &content;
				d.SetStatusForTest(DBcore::Connected);
				return true;
			};
			hs::db::ZoneSessionSync st;
			TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 2, st, fn)); // boot: the content session untouched
			TEST_ASSERT(content.GetOptions().SameAs(O{}));
			TEST_ASSERT_EQUALS(content_reconnects, 0);
			st.running = true;
			TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 2, st, fn));
			TEST_ASSERT(content.GetOptions().SameAs(O::WithStrictTimeouts(O{})));
			TEST_ASSERT_EQUALS(content_reconnects, 1);
			TEST_ASSERT(hs::db::SyncZoneSessions(db, content, 1, st, fn)); // below 2: the defaults again
			TEST_ASSERT(content.GetOptions().SameAs(O{}));
			TEST_ASSERT_EQUALS(content_reconnects, 2);
		}
	}

	// The host's sessions: strict at 2 (host start or a rules reload), the defaults again below 2, once each change
	void SyncPlainSessionsTest()
	{
		using O      = DBcoreOptions;
		uint64_t now = 1;
		{
			Fake host(&now);
			Fake content(&now);
			content.SetMySQL(host);
			Reconnects rc;
			TEST_ASSERT(hs::db::SyncPlainSessions(host, content, 1, rc.Fn()) == hs::db::PlainSync::Unchanged);
			TEST_ASSERT(hs::db::SyncPlainSessions(host, content, 2, rc.Fn()) == hs::db::PlainSync::Applied);
			TEST_ASSERT(host.GetOptions().SameAs(O::WithStrictTimeouts(O{})));
			TEST_ASSERT(content.GetOptions().SameAs(O::WithStrictTimeouts(O{})));
			TEST_ASSERT_EQUALS(rc.calls, 1); // the shared session is replaced once, by its owner
			TEST_ASSERT(hs::db::SyncPlainSessions(host, content, 3, rc.Fn()) == hs::db::PlainSync::Unchanged);
			TEST_ASSERT(hs::db::SyncPlainSessions(host, content, 0, rc.Fn()) == hs::db::PlainSync::Applied);
			TEST_ASSERT(host.GetOptions().SameAs(O{}) && content.GetOptions().SameAs(O{}));
			TEST_ASSERT_EQUALS(rc.calls, 2);
		}
		{
			Fake       host(&now);
			Fake       content(&now); // a content server
			Reconnects rc;
			rc.refuse = true;
			TEST_ASSERT(hs::db::SyncPlainSessions(host, content, 2, rc.Fn()) == hs::db::PlainSync::Refused);
			TEST_ASSERT_EQUALS(rc.calls, 2);
			TEST_ASSERT(content.GetOptions().SameAs(O::WithStrictTimeouts(O{}))); // set: they apply at its next connect
		}
	}
};
