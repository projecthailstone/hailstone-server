#pragma once

// common/hs_zone_owner (docs/server/zone-state.md 9.2, slice S5-13): zone ownership, the epoch and the lease.
//
// ZoneOwnerTest, with a scripted hs_zone_owner (FakeOwnerDb) and a scripted DBcore: the statements; the settings'
// range; a take makes the row and takes epoch + 1 with a new uid era, from a live owner too, and retries a lost race;
// renew, moved and a gone row; release keeps the epoch; the era raise; the zone participant's check; the verdicts and
// what each unit mode does with them (moved and expired stop the zone only at 2 or more); the renewer: renews while
// booting without a tick, skips a zone whose ticks stopped until its lease expires, a DB error and a missing
// connection expire it, a moved epoch is for good, held renewals expire it, a renewal that comes back in time keeps it,
// the era goes out with a renewal, a removed zone is left alone, a connection error drops the connection; a unit that
// wrote a zone-owned table commits at the zone's epoch and rolls back once another host took it.
//
// S5-13b: a lapsed lease is taken again when the row is unchanged (Retake, Reclaim), a moved row or a racing take
// stops the zone, a re-take that cannot be confirmed (DB error, held renewals) stops it as before.
//
// ZoneOwnerLiveTest does take, renew, lapse, the stale epoch's unit, the renewer and the re-take against MariaDB, with
// hs_zone_owner made from the migration's SQL in a test schema. Off unless HS_TEST_DB=1 and HS_TEST_DB_SCHEMA name
// one (utils/zone_state/smoke/s5_13_owner_db.sh makes and drops it).

#include "common/database/database_update.h"
#include "common/dbcore.h"
#include "common/version.h"
#include "common/eqemu_config.h"
#include "common/hs_db_unit.h"
#include "common/hs_zone_owner.h"
#include "common/hs_zone_routing.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

extern const EQEmuConfig* Config;
// Defined in common/database/database_update.cpp (from database_update_manifest_custom.h).
extern std::vector<ManifestEntry> manifest_entries_custom;

namespace zone_owner_test {

namespace zo = hs::zone_owner;

// hs_zone_owner in memory: understands exactly the statements of common/hs_zone_owner.cpp. Affected rows are found
// rows (DBcore connects with CLIENT_FOUND_ROWS). The DB clock is `now` (ms); UNIX_TIMESTAMP() is `unix_now`.
struct FakeOwnerDb : hs::db::FenceConnection {
	struct R {
		uint64      epoch = 0;
		std::string host;
		uint32      era         = 0;
		uint64      lease_until = 0;
	};
	std::map<std::pair<uint32, uint32>, R>       rows;
	uint64                                       now      = 100000;
	uint32                                       unix_now = 1765584000;
	std::vector<std::string>                     sent;
	std::string                                  fail_on;     // a statement containing this fails with fail_error
	uint32                                       fail_error = 0;
	int                                          fail_times = 1;
	std::function<void(const std::string&)>      before;      // runs before each statement (a race, a take by hand)

	static uint64 Num(const std::string& s, const char* re)
	{
		std::smatch m;
		return std::regex_search(s, m, std::regex(re)) ? std::strtoull(m[1].str().c_str(), nullptr, 10) : 0;
	}
	static std::string Text(const std::string& s, const char* re)
	{
		std::smatch m;
		return std::regex_search(s, m, std::regex(re)) ? m[1].str() : std::string();
	}
	static bool Starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }
	std::pair<uint32, uint32> Key(const std::string& q) const
	{
		if (Starts(q, "INSERT")) {
			return {static_cast<uint32>(Num(q, R"(VALUES \((\d+), )")), static_cast<uint32>(Num(q, R"(VALUES \(\d+, (\d+))"))};
		}
		return {static_cast<uint32>(Num(q, R"(`zone_id` = (\d+))")), static_cast<uint32>(Num(q, R"(`instance_id` = (\d+))"))};
	}
	bool Failing(const std::string& q)
	{
		if (!fail_on.empty() && fail_times > 0 && q.find(fail_on) != std::string::npos) {
			--fail_times;
			return true;
		}
		return false;
	}

	uint32 Exec(std::string_view sql, uint64& affected) override
	{
		affected = 0;
		std::string q(sql);
		if (before) {
			before(q);
		}
		sent.push_back(q);
		if (Failing(q)) {
			return fail_error;
		}
		// the re-take (S5-13b) is the renewal with a statement-level lock wait
		static constexpr const char* kStatement = "SET STATEMENT innodb_lock_wait_timeout = 1 FOR ";
		if (Starts(q, kStatement)) {
			q = q.substr(std::string_view(kStatement).size());
		}
		const auto k = Key(q);
		if (Starts(q, "INSERT IGNORE INTO `hs_zone_owner`")) {
			if (!rows.count(k)) {
				rows[k] = R{0, "", 0, now - 1000};
				affected = 1;
			}
			return 0;
		}
		auto it = rows.find(k);
		if (it == rows.end()) {
			return 0;
		}
		R& r = it->second;
		const uint64 where_epoch = Num(q, R"(AND `epoch` = (\d+))");
		if (Starts(q, "UPDATE `hs_zone_owner` SET `epoch` = `epoch` + 1")) {
			// Check the lease after the simulated racing statement, as the conditional UPDATE does.
			const bool require_expired = q.find("AND `lease_until` <= NOW(3)") != std::string::npos;
			if (r.epoch == where_epoch && (!require_expired || r.lease_until <= now)) {
				++r.epoch;
				r.host        = Text(q, R"(`host` = '([^']*)')");
				r.era         = std::min<uint32>(std::max<uint32>(r.era + 1, unix_now), zo::kMaxEra);
				r.lease_until = now + Num(q, R"(INTERVAL (\d+) MICROSECOND)") / 1000;
				affected      = 1;
			}
			return 0;
		}
		const bool mine = r.epoch == where_epoch && r.host == Text(q, R"(`host` = '([^']*)')");
		if (Starts(q, "UPDATE `hs_zone_owner` SET `lease_until` = NOW(3) + INTERVAL")) {
			if (mine) {
				r.lease_until = now + Num(q, R"(INTERVAL (\d+) MICROSECOND)") / 1000;
				affected      = 1;
			}
			return 0;
		}
		if (Starts(q, "UPDATE `hs_zone_owner` SET `lease_until` = NOW(3),")) {
			if (mine) {
				r.lease_until = now;
				affected      = 1;
			}
			return 0;
		}
		if (Starts(q, "UPDATE `hs_zone_owner` SET `uid_era` = GREATEST")) {
			if (mine) {
				r.era    = std::max<uint32>(r.era, static_cast<uint32>(Num(q, R"(GREATEST\(`uid_era`, (\d+)\))")));
				affected = 1;
			}
			return 0;
		}
		return 1064; // not a statement of hs_zone_owner.cpp
	}

	uint32 Select(std::string_view sql, std::vector<hs::db::FenceRow>& out) override
	{
		out.clear();
		const std::string q(sql);
		if (before) {
			before(q);
		}
		sent.push_back(q);
		if (Failing(q)) {
			return fail_error;
		}
		auto it = rows.find(Key(q));
		if (it == rows.end()) {
			return 0;
		}
		const R& r = it->second;
		if (Starts(q, "SELECT `epoch`, `host`, `uid_era`")) {
			out.push_back({std::to_string(r.epoch), r.host, std::to_string(r.era), std::string(r.lease_until > now ? "1" : "0")});
			return 0;
		}
		if (Starts(q, "SELECT `epoch` FROM `hs_zone_owner`")) {
			out.push_back({std::to_string(r.epoch)});
			return 0;
		}
		return 1064;
	}

	std::string Escape(std::string_view s) override { return std::string(s); }

	R& At(uint32 zone_id, uint32 instance_id) { return rows[{zone_id, instance_id}]; }

	size_t Count(const char* prefix) const
	{
		size_t n = 0;
		for (const auto& q : sent) {
			n += q.rfind(prefix, 0) == 0;
		}
		return n;
	}
};

// A connection for Reclaim (S5-13b review): the fake, borrowed; `calls` counts the connections asked for, and
// `refuse` makes the connect fail (a DB that cannot be reached).
inline hs::zone_owner::Renewer::ConnectFn Via(FakeOwnerDb& db, int* calls = nullptr, bool refuse = false)
{
	struct Borrowed : hs::db::FenceConnection {
		FakeOwnerDb* db = nullptr;
		uint32 Exec(std::string_view s, uint64& a) override { return db->Exec(s, a); }
		uint32 Select(std::string_view s, std::vector<hs::db::FenceRow>& r) override { return db->Select(s, r); }
		std::string Escape(std::string_view s) override { return db->Escape(s); }
	};
	return [&db, calls, refuse]() -> std::unique_ptr<hs::db::FenceConnection> {
		if (calls) {
			++*calls;
		}
		if (refuse) {
			return nullptr;
		}
		auto c = std::make_unique<Borrowed>();
		c->db  = &db;
		return c;
	};
}

// A unit fence with no characters: only the zone participant, checked against hs_zone_owner at `epoch`.
struct ZoneOnlyFence : hs::db::Fence {
	uint64 epoch   = 0;
	uint32 zone_id = 0;
	uint32 checked = 0;
	bool On() override { return true; }
	hs::db::HeldLease Held(uint32) override { return hs::db::HeldLease{}; }
	bool CheckZone(hs::db::FenceConnection& conn, uint32 z, uint32 i, std::string& why) override
	{
		++checked;
		if (z != zone_id) {
			return true;
		}
		return zo::CheckZone(conn, z, i, epoch, why);
	}
};

struct FenceScope {
	explicit FenceScope(hs::db::Fence* f) { hs::db::SetFence(f); }
	~FenceScope()
	{
		hs::db::SetFence(nullptr);
		zo::SetThreadZone(0, 0);
	}
};

} // namespace zone_owner_test

class ZoneOwnerTest : public Test::Suite {
public:
	ZoneOwnerTest()
	{
		TEST_ADD(ZoneOwnerTest::SqlTest);
		TEST_ADD(ZoneOwnerTest::SettingsTest);
		TEST_ADD(ZoneOwnerTest::TakeTest);
		TEST_ADD(ZoneOwnerTest::TakeRaceTest);
		TEST_ADD(ZoneOwnerTest::RenewTest);
		TEST_ADD(ZoneOwnerTest::ReleaseAndEraTest);
		TEST_ADD(ZoneOwnerTest::CheckZoneTest);
		TEST_ADD(ZoneOwnerTest::VerdictTest);
		TEST_ADD(ZoneOwnerTest::RenewerTest);
		TEST_ADD(ZoneOwnerTest::RenewerTicksTest);
		TEST_ADD(ZoneOwnerTest::RenewerFailuresTest);
		TEST_ADD(ZoneOwnerTest::RenewerThreadTest);
		TEST_ADD(ZoneOwnerTest::RenewerRemoveDuringRoundTest);
		TEST_ADD(ZoneOwnerTest::LastActivityTest);
		TEST_ADD(ZoneOwnerTest::UnitFenceTest);
		TEST_ADD(ZoneOwnerTest::MigrationTest);
		TEST_ADD(ZoneOwnerTest::WorldSeedTest);
		TEST_ADD(ZoneOwnerTest::RetakeTest);
		TEST_ADD(ZoneOwnerTest::RetakeRaceTest);
		TEST_ADD(ZoneOwnerTest::ReclaimUnmovedTest);
		TEST_ADD(ZoneOwnerTest::ReclaimMovedTest);
		TEST_ADD(ZoneOwnerTest::ReclaimNotConfirmedTest);
		TEST_ADD(ZoneOwnerTest::ReclaimCutFromDbTest);
	}

private:
	using Fake = zone_owner_test::FakeOwnerDb;

	// S5-13b: a lapsed lease is taken again with the renewal's conditional UPDATE when the row is unchanged
	void RetakeTest()
	{
		namespace zo = hs::zone_owner;
		Fake       db;
		const auto t = zo::Take(db, 22, 0, "host-a", 3000);
		// the lease lapsed in the DB (nobody renewed it): unmoved, so it is taken again and is live from now
		db.now += 10000;
		TEST_ASSERT(db.At(22, 0).lease_until < db.now);
		auto r = zo::Retake(db, 22, 0, t.epoch, "host-a", 3000);
		TEST_ASSERT(r.outcome == zo::RetakeOutcome::Retaken);
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, db.now + 3000);
		TEST_ASSERT_EQUALS(db.At(22, 0).epoch, t.epoch); // the epoch never moves in a re-take
		TEST_ASSERT_EQUALS(db.Count("SET STATEMENT innodb_lock_wait_timeout = 1 FOR UPDATE `hs_zone_owner` SET `lease_until`"), size_t{1});

		// moved: another host took the epoch while the lease had lapsed; nothing is written
		TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok);
		const auto lease_b = db.At(22, 0).lease_until;
		r = zo::Retake(db, 22, 0, t.epoch, "host-a", 3000);
		TEST_ASSERT(r.outcome == zo::RetakeOutcome::Moved && r.row.found && r.row.epoch == t.epoch + 1 && r.row.host == "host-b");
		TEST_ASSERT_EQUALS(db.Count("SET STATEMENT"), size_t{1});
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, lease_b);
		// the same epoch with another host's name is not ours either
		db.At(22, 0) = Fake::R{9, "host-z", 1, db.now - 1};
		TEST_ASSERT(zo::Retake(db, 22, 0, 9, "host-y", 3000).outcome == zo::RetakeOutcome::Moved);
		// the row is gone: moved, row not found
		db.rows.erase({22, 0});
		r = zo::Retake(db, 22, 0, 9, "host-z", 3000);
		TEST_ASSERT(r.outcome == zo::RetakeOutcome::Moved && !r.row.found);

		// errors: the read, or the update (a row lock held past the statement's 1 s), are errors, not moves
		db.At(22, 0) = Fake::R{4, "host-a", 1, db.now - 1};
		db.fail_on    = "SELECT `epoch`, `host`";
		db.fail_error = 2013;
		db.fail_times = 1;
		r             = zo::Retake(db, 22, 0, 4, "host-a", 3000);
		TEST_ASSERT(r.outcome == zo::RetakeOutcome::Error && !r.error.empty());
		db.fail_on    = "SET STATEMENT";
		db.fail_error = 1205;
		db.fail_times = 1;
		r             = zo::Retake(db, 22, 0, 4, "host-a", 3000);
		TEST_ASSERT(r.outcome == zo::RetakeOutcome::Error && r.error.find("1205") != std::string::npos);
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, db.now - 1);
		TEST_ASSERT(zo::Retake(db, 22, 0, 4, "host-a", 3000).outcome == zo::RetakeOutcome::Retaken);
	}

	// S5-13b: a real take between the re-take's read and its update wins; the re-take loses cleanly (Moved)
	void RetakeRaceTest()
	{
		namespace zo = hs::zone_owner;
		Fake       db;
		const auto t = zo::Take(db, 22, 0, "host-a", 3000);
		db.now += 10000;
		bool raced = false;
		db.before = [&](const std::string& q) {
			if (!raced && q.rfind("SET STATEMENT", 0) == 0) {
				raced = true; // set first: the take below comes through here too
				TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok); // a second host boots the zone now
			}
		};
		const auto r = zo::Retake(db, 22, 0, t.epoch, "host-a", 3000);
		TEST_ASSERT(raced);
		TEST_ASSERT(r.outcome == zo::RetakeOutcome::Moved && r.row.epoch == t.epoch + 1 && r.row.host == "host-b");
		// the other host's take stands: its epoch, its host, its lease
		TEST_ASSERT_EQUALS(db.At(22, 0).epoch, t.epoch + 1);
		TEST_ASSERT_EQUALS(db.At(22, 0).host, std::string("host-b"));
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, db.now + 3000);
		// and the fence agrees: a unit of the old epoch fails its zone check
		std::string why;
		TEST_ASSERT(!zo::CheckZone(db, 22, 0, t.epoch, why));
		TEST_ASSERT(zo::CheckZone(db, 22, 0, t.epoch + 1, why));
	}

	// a zone (lease 3 s, renewed every 1 s) whose ticks stop at `now` until the lease expires; returns its id
	static uint64 LapsedZone(hs::zone_owner::Renewer& r, Fake& db, uint64& now, uint64& tick_end, uint64& epoch)
	{
		namespace zo = hs::zone_owner;
		const auto t = zo::Take(db, 22, 0, "host-a", 3000);
		epoch        = t.epoch;
		const uint64 id = r.Add(22, 0, t.epoch, "host-a", 3000, now, [&tick_end](uint64) { return tick_end; });
		r.Running(id, now);
		tick_end = now;
		for (int i = 0; i < 7; ++i) { // a long tick: no tick end for 7 s
			now += 1000;
			db.now += 1000;
			r.RenewOnce(&db, now);
		}
		return id;
	}

	// expired, nobody took the zone: the zone takes its lease again and runs on (Held), at every unit mode >= 2
	void ReclaimUnmovedTest()
	{
		namespace zo = hs::zone_owner;
		Fake        db;
		zo::Renewer r;
		uint64      now = 10000, tick_end = 0, epoch = 0;
		const uint64 id = LapsedZone(r, db, now, tick_end, epoch);
		auto l = r.Get(id);
		TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Expired && l->errors > 0);
		TEST_ASSERT(zo::Decide(zo::Verdict::Expired, 2) == zo::Action::Stop); // before S5-13b: the zone stopped here
		TEST_ASSERT(db.At(22, 0).lease_until < db.now);                       // lapsed in the DB too
		const uint64 renewals = l->renewals;
		tick_end = now; // the long tick ended; the zone thread checks before the renewer's next round
		std::string why;
		TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Held);
		l = r.Get(id);
		TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Held && l->last_ok_ms == now && l->errors == 0 && l->last_error.empty());
		TEST_ASSERT_EQUALS(l->renewals, renewals + 1);
		TEST_ASSERT(!l->moved);
		TEST_ASSERT_EQUALS(db.At(22, 0).epoch, epoch);
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, db.now + 3000);
		// the renewer carries on as before
		now += 1000;
		db.now += 1000;
		tick_end = now;
		r.RenewOnce(&db, now);
		TEST_ASSERT(r.Get(id)->renewals == renewals + 2 && zo::Judge(*r.Get(id), now) == zo::Verdict::Held);
		// a second long tick: taken again once more
		for (int i = 0; i < 7; ++i) {
			now += 1000;
			db.now += 1000;
			r.RenewOnce(&db, now);
		}
		TEST_ASSERT(zo::Judge(*r.Get(id), now) == zo::Verdict::Expired);
		TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Held);
		// the re-take's own clock: a re-take never moves the lease's start back
		TEST_ASSERT(r.Retaken(id, epoch, now - 5000) && r.Get(id)->last_ok_ms == now);
		TEST_ASSERT(!r.Retaken(id, epoch + 1, now)); // not this lease's epoch
	}

	// expired and moved (another host took the zone while the lease had lapsed, or the row is gone): stop
	void ReclaimMovedTest()
	{
		namespace zo = hs::zone_owner;
		{
			Fake        db;
			zo::Renewer r;
			uint64      now = 10000, tick_end = 0, epoch = 0;
			const uint64 id = LapsedZone(r, db, now, tick_end, epoch);
			TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok); // the takeover the lapse allowed
			std::string why;
			TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Moved);
			TEST_ASSERT(why.find("epoch " + std::to_string(epoch + 1)) != std::string::npos && why.find("host-b") != std::string::npos);
			auto l = r.Get(id);
			TEST_ASSERT(l->moved && l->moved_epoch == epoch + 1 && l->moved_host == "host-b");
			TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Moved); // for good
			TEST_ASSERT_EQUALS(db.At(22, 0).host, std::string("host-b"));
			const size_t sent = db.sent.size();
			r.RenewOnce(&db, now + 1000); // a moved zone is not renewed any more
			TEST_ASSERT(zo::Reclaim(r, id, Via(db), now + 1000, why) == zo::Verdict::Moved);
			TEST_ASSERT_EQUALS(db.sent.size(), sent);
		}
		{
			Fake        db;
			zo::Renewer r;
			uint64      now = 10000, tick_end = 0, epoch = 0;
			const uint64 id = LapsedZone(r, db, now, tick_end, epoch);
			db.rows.erase({22, 0});
			std::string why;
			TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Moved);
			TEST_ASSERT(why.find("gone") != std::string::npos && r.Get(id)->moved && r.Get(id)->moved_epoch == 0);
		}
		{
			// a take races the re-take (between its read and its update): the re-take loses, the zone stops
			Fake        db;
			zo::Renewer r;
			uint64      now = 10000, tick_end = 0, epoch = 0;
			const uint64 id = LapsedZone(r, db, now, tick_end, epoch);
			bool raced = false;
			db.before  = [&](const std::string& q) {
				if (!raced && q.rfind("SET STATEMENT", 0) == 0) {
					raced = true;
					TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok);
				}
			};
			std::string why;
			TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Moved);
			TEST_ASSERT(r.Get(id)->moved && r.Get(id)->moved_host == "host-b");
			TEST_ASSERT_EQUALS(db.At(22, 0).epoch, epoch + 1);
		}
	}

	// a re-take that cannot be confirmed stops the zone as before: a DB error, held renewals, an unknown zone
	void ReclaimNotConfirmedTest()
	{
		namespace zo = hs::zone_owner;
		Fake        db;
		zo::Renewer r;
		uint64      now = 10000, tick_end = 0, epoch = 0;
		const uint64 id = LapsedZone(r, db, now, tick_end, epoch);
		std::string why;
		db.fail_on    = "SET STATEMENT";
		db.fail_error = 1205; // the row is locked past the statement's 1 s
		db.fail_times = 1;
		TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Expired);
		TEST_ASSERT(why.find("1205") != std::string::npos && !r.Get(id)->moved);
		db.fail_on    = "SELECT `epoch`, `host`";
		db.fail_error = 2013;
		db.fail_times = 1;
		TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Expired);
		// #zonestate owner hold stands for a DB that does not answer: no statement, expired
		r.HoldRenewals(id, now + 5000);
		const size_t sent = db.sent.size();
		TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Expired);
		TEST_ASSERT(why.find("held") != std::string::npos);
		TEST_ASSERT_EQUALS(db.sent.size(), sent);
		r.HoldRenewals(id, 0);
		// an unknown zone (removed): expired, nothing sent
		TEST_ASSERT(zo::Reclaim(r, id + 100, Via(db), now, why) == zo::Verdict::Expired);
		TEST_ASSERT_EQUALS(db.sent.size(), sent);
		// once the DB answers again it is taken again
		TEST_ASSERT(zo::Reclaim(r, id, Via(db), now, why) == zo::Verdict::Held);
		r.Remove(id);
		TEST_ASSERT(!r.Retaken(id, epoch, now));
	}

	// review fix: a lapse in which the renewer failed on the DB (an owner cut from the DB, zone-state.md 9.2) stops
	// at once: Reclaim asks for no connection and sends nothing, so the zone thread never waits on a dead DB
	void ReclaimCutFromDbTest()
	{
		namespace zo = hs::zone_owner;
		{
			// the renewer's rounds fail on the DB (lost connection) while the zone ticks on: expired, no statement
			Fake        db;
			zo::Renewer r;
			uint64      now = 10000, tick_end = now;
			const auto  t  = zo::Take(db, 22, 0, "host-a", 3000);
			const uint64 id = r.Add(22, 0, t.epoch, "host-a", 3000, now, [&tick_end](uint64) { return tick_end; });
			r.Running(id, now);
			db.fail_on    = "UPDATE `hs_zone_owner` SET `lease_until`";
			db.fail_error = 2013;
			db.fail_times = 100;
			for (int i = 0; i < 4; ++i) {
				now += 1000;
				tick_end = now;
				r.RenewOnce(&db, now);
			}
			auto l = r.Get(id);
			TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Expired && l->db_errors == l->errors && l->db_errors > 0);
			TEST_ASSERT(l->last_db_error.find("2013") != std::string::npos);
			int          calls = 0;
			const size_t sent  = db.sent.size();
			std::string  why;
			TEST_ASSERT(zo::Reclaim(r, id, Via(db, &calls), now, why) == zo::Verdict::Expired);
			TEST_ASSERT_EQUALS(calls, 0);
			TEST_ASSERT_EQUALS(db.sent.size(), sent);
			TEST_ASSERT(why.find("2013") != std::string::npos && !r.Get(id)->moved);
			// no connection at all (the renewer could not connect): the same
			r.RenewOnce(nullptr, now + 1000);
			TEST_ASSERT(r.Get(id)->last_db_error == "no DB connection");
			TEST_ASSERT(zo::Reclaim(r, id, Via(db, &calls), now + 1000, why) == zo::Verdict::Expired && calls == 0);
		}
		{
			// a round that failed on the DB, then a long tick (skips): not a long tick alone, stop
			Fake        db;
			zo::Renewer r;
			uint64      now = 10000, tick_end = now;
			const auto  t  = zo::Take(db, 22, 0, "host-a", 3000);
			const uint64 id = r.Add(22, 0, t.epoch, "host-a", 3000, now, [&tick_end](uint64) { return tick_end; });
			r.Running(id, now);
			now += 1000;
			tick_end = now; // the last tick end before the long tick
			r.RenewOnce(&db, now);
			TEST_ASSERT(r.Get(id)->errors == 0);
			for (int i = 0; i < 3; ++i) { // within the lease of the last tick end: the DB rounds fail
				now += 1000;
				r.RenewOnce(nullptr, now);
			}
			now += 1000;
			r.RenewOnce(&db, now); // a lease past the last tick end: a long-tick skip
			TEST_ASSERT(r.Get(id)->errors == 4 && r.Get(id)->db_errors == 3);
			TEST_ASSERT(r.Get(id)->last_error.find("no tick ended") != std::string::npos);
			auto l = r.Get(id);
			TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Expired);
			int         calls = 0;
			std::string why;
			TEST_ASSERT(zo::Reclaim(r, id, Via(db, &calls), now, why) == zo::Verdict::Expired && calls == 0);
			TEST_ASSERT(why.find("no DB connection") != std::string::npos);
			// held rounds count as the DB not answering too, after the hold ends
			calls = 0;
			Fake        db2;
			zo::Renewer r2;
			uint64      now2 = 10000, tick2 = 0, epoch2 = 0;
			const uint64 id2 = LapsedZone(r2, db2, now2, tick2, epoch2);
			r2.HoldRenewals(id2, now2 + 1500);
			r2.RenewOnce(&db2, now2 + 1000);
			TEST_ASSERT(r2.Get(id2)->db_errors == 1);
			TEST_ASSERT(zo::Reclaim(r2, id2, Via(db2, &calls), now2 + 2000, why) == zo::Verdict::Expired && calls == 0);
		}
		{
			// a lapse of long-tick skips alone, but the re-take cannot connect: expired (one attempt, no retry)
			Fake        db;
			zo::Renewer r;
			uint64      now = 10000, tick_end = 0, epoch = 0;
			const uint64 id = LapsedZone(r, db, now, tick_end, epoch);
			int         calls = 0;
			std::string why;
			TEST_ASSERT(zo::Reclaim(r, id, Via(db, &calls, true), now, why) == zo::Verdict::Expired);
			TEST_ASSERT(calls == 1 && why.find("no DB connection") != std::string::npos);
			// a null connect function: the same, nothing sent
			TEST_ASSERT(zo::Reclaim(r, id, zo::Renewer::ConnectFn{}, now, why) == zo::Verdict::Expired);
			// the DB answers: taken again, and the renewal's success clears the DB-error count for the next lapse
			TEST_ASSERT(zo::Reclaim(r, id, Via(db, &calls), now, why) == zo::Verdict::Held && calls == 2);
			tick_end = now; // the long tick ended
			r.RenewOnce(nullptr, now + 500);
			TEST_ASSERT(r.Get(id)->db_errors == 1);
			tick_end = now + 1000;
			r.RenewOnce(&db, now + 1000);
			TEST_ASSERT(r.Get(id)->db_errors == 0 && r.Get(id)->last_db_error.empty());
		}
	}

	void SqlTest()
	{
		namespace zo = hs::zone_owner;
		const auto take = zo::TakeSql(22, 3, 7, "host-a", 3000);
		TEST_ASSERT(take.find("SET `epoch` = `epoch` + 1, `host` = 'host-a'") != std::string::npos);
		TEST_ASSERT(take.find("`uid_era` = LEAST(GREATEST(`uid_era` + 1, UNIX_TIMESTAMP()), 2147483647)") != std::string::npos);
		TEST_ASSERT(take.find("`lease_until` = NOW(3) + INTERVAL 3000000 MICROSECOND") != std::string::npos);
		TEST_ASSERT(take.find("WHERE `zone_id` = 22 AND `instance_id` = 3 AND `epoch` = 7") != std::string::npos);
		const auto renew = zo::RenewSql(22, 3, 8, "host-a", 3000);
		TEST_ASSERT(renew.find("WHERE `zone_id` = 22 AND `instance_id` = 3 AND `epoch` = 8 AND `host` = 'host-a'") != std::string::npos);
		TEST_ASSERT(renew.find("epoch` + 1") == std::string::npos); // a renewal never moves the epoch
		TEST_ASSERT(zo::ReleaseSql(22, 3, 8, "h").find("SET `lease_until` = NOW(3), `updated_at` = NOW(3) WHERE") != std::string::npos);
		TEST_ASSERT(zo::ReleaseSql(22, 3, 8, "h").find("`epoch` = 8 AND `host` = 'h'") != std::string::npos);
		const auto retake = zo::RetakeSql(22, 3, 8, "host-a", 3000);
		TEST_ASSERT(retake == "SET STATEMENT innodb_lock_wait_timeout = 1 FOR " + renew); // the renewal, 1 s lock wait
		TEST_ASSERT(zo::CheckSql(22, 3) ==
			"SELECT `epoch` FROM `hs_zone_owner` WHERE `zone_id` = 22 AND `instance_id` = 3 LOCK IN SHARE MODE");
		TEST_ASSERT(hs::db::ClassifyStatement(zo::CheckSql(22, 3)) == hs::db::StatementKind::LockingRead);
		TEST_ASSERT(zo::RaiseEraSql(22, 3, 8, "h", 0xFFFFFFFFu).find("GREATEST(`uid_era`, 2147483647)") != std::string::npos);
		TEST_ASSERT(zo::EnsureRowSql(22, 3).rfind("INSERT IGNORE INTO `hs_zone_owner`", 0) == 0);
		TEST_ASSERT(std::string(zo::kCreateSql).find("PRIMARY KEY (`zone_id`, `instance_id`)") != std::string::npos);
		const auto host = zo::HostId();
		TEST_ASSERT(!host.empty() && host.size() <= 64 && host.find('-') != std::string::npos);
	}

	void SettingsTest()
	{
		namespace zo = hs::zone_owner;
		auto s = zo::MakeSettings(3000, 1000);
		TEST_ASSERT(s.lease_ms == 3000 && s.renew_ms == 1000);
		s = zo::MakeSettings(100, 5000); // lease up to 500; renew at most half of it
		TEST_ASSERT(s.lease_ms == 500 && s.renew_ms == 250);
		s = zo::MakeSettings(1000000, 10);
		TEST_ASSERT(s.lease_ms == 60000 && s.renew_ms == 100);
		s = zo::MakeSettings(3000, 2500);
		TEST_ASSERT(s.renew_ms == 1500);
	}

	void TakeTest()
	{
		namespace zo = hs::zone_owner;
		Fake db;
		// no row: made, then epoch 0 -> 1, the era from the clock
		auto t = zo::Take(db, 22, 0, "host-a", 3000);
		TEST_ASSERT(t.ok);
		TEST_ASSERT_EQUALS(t.epoch, uint64{1});
		TEST_ASSERT_EQUALS(t.uid_era, db.unix_now);
		TEST_ASSERT(t.before.found && !t.before.live && t.before.epoch == 0);
		TEST_ASSERT_EQUALS(db.Count("INSERT IGNORE"), size_t{1});
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, db.now + 3000);

		// a second boot in the same second: the era still goes up
		db.now += 10;
		t = zo::Take(db, 22, 0, "host-b", 3000);
		TEST_ASSERT(t.ok && t.epoch == 2 && t.uid_era == db.unix_now + 1);
		// it took the zone from a live owner: the take says so
		TEST_ASSERT(t.before.live && t.before.host == "host-a" && t.before.epoch == 1);

		// an instance has a row of its own
		t = zo::Take(db, 22, 5, "host-a", 3000);
		TEST_ASSERT(t.ok && t.epoch == 1);
		TEST_ASSERT_EQUALS(db.rows.size(), size_t{2});

		// an era at the top stays there (31 bits)
		db.At(30, 0) = Fake::R{4, "x", zo::kMaxEra, 0};
		t = zo::Take(db, 30, 0, "host-a", 3000);
		TEST_ASSERT(t.ok && t.epoch == 5 && t.uid_era == zo::kMaxEra);

		// a DB error: no take
		db.fail_on    = "UPDATE `hs_zone_owner` SET `epoch`";
		db.fail_error = 2013;
		t             = zo::Take(db, 22, 0, "host-c", 3000);
		TEST_ASSERT(!t.ok && t.error.find("2013") != std::string::npos);
		TEST_ASSERT_EQUALS(db.At(22, 0).epoch, uint64{2});
	}

	void TakeRaceTest()
	{
		namespace zo = hs::zone_owner;
		Fake db;
		TEST_ASSERT(zo::Take(db, 22, 0, "host-a", 3000).ok);
		// another host takes between our read and our update, once: we read again and take the next epoch
		int races = 1;
		db.before = [&](const std::string& q) {
			if (races > 0 && q.rfind("UPDATE `hs_zone_owner` SET `epoch`", 0) == 0) {
				--races;
				auto& r = db.At(22, 0);
				++r.epoch;
				r.host = "host-x";
			}
		};
		auto t = zo::Take(db, 22, 0, "host-b", 3000);
		TEST_ASSERT(t.ok && t.epoch == 3);
		TEST_ASSERT_EQUALS(db.At(22, 0).host, std::string("host-b"));
		// always beaten: three tries, then no take
		races = 100;
		t     = zo::Take(db, 22, 0, "host-c", 3000);
		TEST_ASSERT(!t.ok && t.error.find("three takes") != std::string::npos);
	}

	void RenewTest()
	{
		namespace zo = hs::zone_owner;
		Fake db;
		const auto t = zo::Take(db, 22, 0, "host-a", 3000);
		db.now += 900;
		auto r = zo::Renew(db, 22, 0, t.epoch, "host-a", 3000);
		TEST_ASSERT(r.outcome == zo::RenewOutcome::Renewed);
		TEST_ASSERT_EQUALS(db.At(22, 0).lease_until, db.now + 3000);
		// another host took the epoch: moved, with the row as it is now
		TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok);
		r = zo::Renew(db, 22, 0, t.epoch, "host-a", 3000);
		TEST_ASSERT(r.outcome == zo::RenewOutcome::Moved);
		TEST_ASSERT(r.row.found && r.row.epoch == 2 && r.row.host == "host-b");
		// the same epoch with another host's name is not ours either
		db.At(22, 0) = Fake::R{2, "host-z", 1, db.now + 1000};
		TEST_ASSERT(zo::Renew(db, 22, 0, 2, "host-b", 3000).outcome == zo::RenewOutcome::Moved);
		// the row is gone: moved, row not found
		db.rows.erase({22, 0});
		r = zo::Renew(db, 22, 0, 2, "host-b", 3000);
		TEST_ASSERT(r.outcome == zo::RenewOutcome::Moved && !r.row.found);
		// a DB error is an error, with its number
		TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok);
		db.fail_on    = "UPDATE `hs_zone_owner` SET `lease_until` = NOW(3) + INTERVAL";
		db.fail_error = 1205;
		r             = zo::Renew(db, 22, 0, 1, "host-b", 3000);
		TEST_ASSERT(r.outcome == zo::RenewOutcome::Error && r.error_number == 1205);
		TEST_ASSERT(!zo::IsConnectionError(1205) && zo::IsConnectionError(2013) && zo::IsConnectionError(2006));
	}

	void ReleaseAndEraTest()
	{
		namespace zo = hs::zone_owner;
		Fake db;
		const auto  t = zo::Take(db, 22, 0, "host-a", 3000);
		std::string error;
		TEST_ASSERT(zo::RaiseEra(db, 22, 0, t.epoch, "host-a", t.uid_era + 5, error));
		TEST_ASSERT_EQUALS(db.At(22, 0).era, t.uid_era + 5);
		TEST_ASSERT(zo::RaiseEra(db, 22, 0, t.epoch, "host-a", 3, error)); // never lowers it
		TEST_ASSERT_EQUALS(db.At(22, 0).era, t.uid_era + 5);
		db.now += 500;
		TEST_ASSERT(zo::Release(db, 22, 0, t.epoch, "host-a", error));
		zo::Row row;
		TEST_ASSERT(zo::ReadRow(db, 22, 0, row, error));
		TEST_ASSERT(row.found && !row.live && row.epoch == t.epoch); // the epoch stays
		// the next boot takes the next epoch, and the era goes on from the raised one
		const auto t2 = zo::Take(db, 22, 0, "host-b", 3000);
		TEST_ASSERT(t2.ok && t2.epoch == t.epoch + 1 && t2.uid_era == t.uid_era + 6);
		// an old owner's release changes nothing
		TEST_ASSERT(!zo::Release(db, 22, 0, t.epoch, "host-a", error));
		TEST_ASSERT(zo::ReadRow(db, 22, 0, row, error) && row.live);
		TEST_ASSERT(!zo::RaiseEra(db, 22, 0, t.epoch, "host-a", zo::kMaxEra, error));
	}

	void CheckZoneTest()
	{
		namespace zo = hs::zone_owner;
		Fake        db;
		std::string why;
		TEST_ASSERT(!zo::CheckZone(db, 22, 0, 1, why)); // no row
		TEST_ASSERT(why.find("no owner row") != std::string::npos);
		const auto t = zo::Take(db, 22, 0, "host-a", 3000);
		TEST_ASSERT(zo::CheckZone(db, 22, 0, t.epoch, why));
		TEST_ASSERT(db.sent.back() == zo::CheckSql(22, 0));
		TEST_ASSERT(zo::Take(db, 22, 0, "host-b", 3000).ok);
		TEST_ASSERT(!zo::CheckZone(db, 22, 0, t.epoch, why));
		TEST_ASSERT(why.find("the zone's epoch is 2, this zone holds 1") != std::string::npos);
		db.fail_on    = "LOCK IN SHARE MODE";
		db.fail_error = 1205;
		TEST_ASSERT(!zo::CheckZone(db, 22, 0, 2, why));
		TEST_ASSERT(why.find("1205") != std::string::npos);
	}

	void VerdictTest()
	{
		namespace zo = hs::zone_owner;
		zo::Lease l;
		l.lease_ms   = 3000;
		l.last_ok_ms = 1000;
		TEST_ASSERT(zo::Judge(l, 1000) == zo::Verdict::Held);
		TEST_ASSERT(zo::Judge(l, 3999) == zo::Verdict::Held);
		TEST_ASSERT(zo::Judge(l, 4000) == zo::Verdict::Expired);
		l.moved = true;
		TEST_ASSERT(zo::Judge(l, 1000) == zo::Verdict::Moved); // at once
		// the self-stop acts only at Hailstorm:UnitMode 2 or more; below it only logs
		for (int mode = 0; mode <= 3; ++mode) {
			TEST_ASSERT(zo::Decide(zo::Verdict::Held, mode) == zo::Action::None);
			const auto want = mode >= 2 ? zo::Action::Stop : zo::Action::WouldStop;
			TEST_ASSERT(zo::Decide(zo::Verdict::Moved, mode) == want);
			TEST_ASSERT(zo::Decide(zo::Verdict::Expired, mode) == want);
		}
		TEST_ASSERT(std::string(zo::ActionName(zo::Action::WouldStop)) == "would stop");
		TEST_ASSERT(std::string(zo::VerdictName(zo::Verdict::Expired)) == "expired");
	}

	void RenewerTest()
	{
		namespace zo = hs::zone_owner;
		Fake         db;
		zo::Renewer  r;
		const auto   t  = zo::Take(db, 22, 0, "host-a", 3000);
		uint64       now = 1000;
		const uint64 id  = r.Add(22, 0, t.epoch, "host-a", 3000, now, {});
		TEST_ASSERT_EQUALS(r.Count(), size_t{1});
		now += 1000;
		TEST_ASSERT(!r.RenewOnce(&db, now));
		auto l = r.Get(id);
		TEST_ASSERT(l && l->renewals == 1 && l->last_ok_ms == now && l->errors == 0);
		TEST_ASSERT(zo::Judge(*l, now + 2999) == zo::Verdict::Held);

		// the era of a counter wrap goes out with the next renewal
		r.PostEra(id, t.uid_era + 1);
		now += 1000;
		r.RenewOnce(&db, now);
		TEST_ASSERT_EQUALS(db.At(22, 0).era, t.uid_era + 1);
		TEST_ASSERT_EQUALS(r.Get(id)->pending_era, uint32{0});

		// another host takes the zone by hand: moved at the next round, for good
		db.At(22, 0).epoch = t.epoch + 1;
		db.At(22, 0).host  = "by-hand";
		now += 1000;
		r.RenewOnce(&db, now);
		l = r.Get(id);
		TEST_ASSERT(l->moved && l->moved_epoch == t.epoch + 1 && l->moved_host == "by-hand");
		TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Moved);
		const size_t sent = db.sent.size();
		now += 1000;
		r.RenewOnce(&db, now);
		TEST_ASSERT_EQUALS(db.sent.size(), sent); // a moved zone is not renewed any more

		// a removed zone is gone from the rounds
		r.Remove(id);
		TEST_ASSERT(!r.Get(id) && r.Count() == 0);
		r.RenewOnce(&db, now + 1000);
		TEST_ASSERT_EQUALS(db.sent.size(), sent);
	}

	void RenewerTicksTest()
	{
		namespace zo = hs::zone_owner;
		Fake        db;
		zo::Renewer r;
		const auto  t        = zo::Take(db, 22, 0, "host-a", 3000);
		uint64      now      = 10000;
		uint64      tick_end = 0;
		const uint64 id      = r.Add(22, 0, t.epoch, "host-a", 3000, now, [&tick_end](uint64) { return tick_end; });
		// booting (no tick yet, and a boot may take long): renewed anyway
		for (int i = 0; i < 6; ++i) {
			now += 1000;
			r.RenewOnce(&db, now);
		}
		TEST_ASSERT_EQUALS(r.Get(id)->renewals, uint64{6});
		r.Running(id, now);
		// running: renewed while its last tick ended within the lease
		tick_end = now;
		now += 1000;
		r.RenewOnce(&db, now);
		TEST_ASSERT_EQUALS(r.Get(id)->renewals, uint64{7});
		// its ticks stopped (a hung zone): renewed while its last tick is within the lease (2 more rounds), then not;
		// the lease expires 3 s after the last renewal
		for (int i = 0; i < 6; ++i) {
			now += 1000;
			r.RenewOnce(&db, now);
		}
		auto l = r.Get(id);
		TEST_ASSERT(l->renewals == 9 && l->errors == 4);
		TEST_ASSERT(l->last_error.find("no tick ended") != std::string::npos);
		TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Expired && now - l->last_ok_ms == 4000);
		// a tick ends again: renewed (its epoch is still its own), held again
		tick_end = now;
		now += 100;
		r.RenewOnce(&db, now);
		l = r.Get(id);
		TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Held && l->errors == 0);
	}

	void RenewerFailuresTest()
	{
		namespace zo = hs::zone_owner;
		Fake        db;
		zo::Renewer r;
		const auto  t   = zo::Take(db, 22, 0, "host-a", 3000);
		uint64      now = 10000;
		const uint64 id = r.Add(22, 0, t.epoch, "host-a", 3000, now, {});
		// the DB does not answer: two failed rounds are still inside the lease; the third round is past it
		db.fail_on    = "SET `lease_until` = NOW(3) + INTERVAL";
		db.fail_error = 1205;
		db.fail_times = 3;
		now += 1000;
		TEST_ASSERT(!r.RenewOnce(&db, now)); // a lock wait keeps the connection
		now += 1000;
		r.RenewOnce(&db, now);
		TEST_ASSERT(zo::Judge(*r.Get(id), now) == zo::Verdict::Held);
		now += 1000;
		r.RenewOnce(&db, now);
		auto l = r.Get(id);
		TEST_ASSERT(l->errors == 3 && zo::Judge(*l, now) == zo::Verdict::Expired);
		TEST_ASSERT(l->last_error.find("1205") != std::string::npos);
		// the DB answers again: renewed (nobody took the epoch), held again
		now += 500;
		r.RenewOnce(&db, now);
		TEST_ASSERT(zo::Judge(*r.Get(id), now) == zo::Verdict::Held);

		// a lost connection: the round says to drop it; no connection is a failed round
		db.fail_on    = "SET `lease_until` = NOW(3) + INTERVAL";
		db.fail_error = 2013;
		db.fail_times = 1;
		now += 1000;
		TEST_ASSERT(r.RenewOnce(&db, now));
		now += 1000;
		TEST_ASSERT(!r.RenewOnce(nullptr, now));
		TEST_ASSERT(r.Get(id)->last_error == "no DB connection");
		now += 1000;
		TEST_ASSERT(zo::Judge(*r.Get(id), now) == zo::Verdict::Expired);

		// held renewals (#zonestate owner hold): skipped until the hold ends, so the lease expires
		r.RenewOnce(&db, now);
		TEST_ASSERT(zo::Judge(*r.Get(id), now) == zo::Verdict::Held);
		r.HoldRenewals(id, now + 10000);
		for (int i = 0; i < 3; ++i) {
			now += 1000;
			r.RenewOnce(&db, now);
		}
		l = r.Get(id);
		TEST_ASSERT(zo::Judge(*l, now) == zo::Verdict::Expired);
		TEST_ASSERT(l->last_error.find("held") != std::string::npos);
	}

	void RenewerThreadTest()
	{
		namespace zo = hs::zone_owner;
		// the thread: rounds on its own, a connection from connect(); Stop joins
		auto        db = std::make_shared<Fake>();
		std::mutex  m;
		const auto  t  = zo::Take(*db, 22, 0, "host-a", 3000);
		struct Shared : hs::db::FenceConnection {
			std::shared_ptr<Fake> db;
			std::mutex*           m;
			uint32 Exec(std::string_view s, uint64& a) override { std::lock_guard l(*m); return db->Exec(s, a); }
			uint32 Select(std::string_view s, std::vector<hs::db::FenceRow>& r) override
			{
				std::lock_guard l(*m);
				return db->Select(s, r);
			}
			std::string Escape(std::string_view s) override { return std::string(s); }
		};
		std::atomic<uint64> clock{1000};
		zo::Renewer         r;
		const uint64        id = r.Add(22, 0, t.epoch, "host-a", 3000, clock.load(), {});
		r.Start(
			[&] {
				auto c = std::make_unique<Shared>();
				c->db  = db;
				c->m   = &m;
				return std::unique_ptr<hs::db::FenceConnection>(std::move(c));
			},
			[&] { return clock.load(); }, 50
		);
		bool renewed = false;
		for (int i = 0; i < 100 && !renewed; ++i) {
			clock += 50;
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			renewed = r.Get(id)->renewals > 0;
		}
		r.Stop();
		TEST_ASSERT(renewed);
		TEST_ASSERT(!r.Started());
	}

	// review fix: a zone removed while a round runs (another zone's renewal slow on the DB, wave 9's three zones in one
	// host) never has its tick function called after Remove returned (the host frees the zone's watch then)
	void RenewerRemoveDuringRoundTest()
	{
		namespace zo = hs::zone_owner;
		Fake        db;
		zo::Renewer r;
		const auto  ta = zo::Take(db, 22, 0, "host-a", 3000);
		const auto  tc = zo::Take(db, 24, 0, "host-a", 3000);
		uint64      now = 10000;
		bool        freed = false;
		int         calls_after_free = 0;
		const uint64 a = r.Add(22, 0, ta.epoch, "host-a", 3000, now, [&](uint64) { return now; });
		const uint64 c = r.Add(24, 0, tc.epoch, "host-a", 3000, now, [&](uint64) {
			if (freed) {
				++calls_after_free;
			}
			return now;
		});
		r.Running(a, now);
		r.Running(c, now);
		// zone A's renewal is "slow": while it runs, zone C ends (Release: Remove) and its watch is freed
		db.before = [&](const std::string& q) {
			if (!freed && q.find("SET `lease_until` = NOW(3) + INTERVAL") != std::string::npos &&
			    q.find("`zone_id` = 22") != std::string::npos) {
				r.Remove(c);
				freed = true;
			}
		};
		now += 1000;
		r.RenewOnce(&db, now);
		TEST_ASSERT(freed);
		TEST_ASSERT_EQUALS(calls_after_free, 0);
		TEST_ASSERT(!r.Get(c) && r.Count() == 1);
		TEST_ASSERT_EQUALS(r.Get(a)->renewals, uint64{1});
		// and C's row was not renewed after it was removed
		db.before = nullptr;
		now += 1000;
		r.RenewOnce(&db, now);
		TEST_ASSERT_EQUALS(calls_after_free, 0);
	}

	// review fix: DB time since the last tick end counts as activity (the watchdog's rule, owner answer 4.3), so a slow
	// statement does not let the lease lapse; the zone's own code does not
	void LastActivityTest()
	{
		namespace zo = hs::zone_owner;
		TEST_ASSERT_EQUALS(zo::LastActivity(0, 500, 10000), uint64{0});
		TEST_ASSERT_EQUALS(zo::LastActivity(10000, 0, 14000), uint64{10000});
		TEST_ASSERT_EQUALS(zo::LastActivity(10000, 3500, 14000), uint64{13500});
		TEST_ASSERT_EQUALS(zo::LastActivity(10000, 9000, 14000), uint64{14000}); // never past now
		// with the renewer: a zone 4 s into one tick, 3.5 s of it on the DB, is renewed; 3.5 s of its own code is not
		Fake        db;
		zo::Renewer r;
		const auto  t   = zo::Take(db, 22, 0, "host-a", 3000);
		uint64      now = 10000;
		uint64      db_ms = 3500;
		const uint64 id = r.Add(22, 0, t.epoch, "host-a", 3000, now, [&](uint64 at) {
			return zo::LastActivity(10000, db_ms, at);
		});
		r.Running(id, now);
		now = 14000;
		r.RenewOnce(&db, now);
		TEST_ASSERT(r.Get(id)->errors == 0 && r.Get(id)->renewals == 1);
		db_ms = 500;
		now   = 14100;
		r.RenewOnce(&db, now);
		TEST_ASSERT(r.Get(id)->errors == 1);
		TEST_ASSERT(r.Get(id)->last_error.find("no tick ended") != std::string::npos);
	}

	// world seeds each zone's highest epoch from hs_zone_owner before its first registration (S5-14's open point): after
	// a world restart an older owner that registers first is stale, and a seed never lowers the epoch
	void WorldSeedTest()
	{
		namespace zr = hs::zone_routing;
		zr::Registry   reg;
		const zr::Key  k{22, 0};
		TEST_ASSERT(!reg.Seeded(k));
		TEST_ASSERT(reg.SeedHighest(k, 5).empty());
		TEST_ASSERT(reg.Seeded(k) && reg.HighestEpoch(k) == 5);
		auto out = reg.Register(1, k, 4, zr::Role::Owner); // the old owner reconnects first
		TEST_ASSERT(out.state == zr::State::Stale && reg.Owner(k) == 0);
		out = reg.Register(2, k, 5, zr::Role::Owner);
		TEST_ASSERT(out.state == zr::State::Owner && reg.Owner(k) == 2);
		TEST_ASSERT(reg.SeedHighest(k, 3).empty() && reg.HighestEpoch(k) == 5); // never lowered
		// a seed above a registered owner makes it stale: the change is returned
		const zr::Key k2{23, 0};
		reg.Register(3, k2, 1, zr::Role::Owner);
		TEST_ASSERT(reg.Owner(k2) == 3);
		const auto changes = reg.SeedHighest(k2, 2);
		TEST_ASSERT(changes.size() == 1 && changes[0].previous == 3 && changes[0].owner == 0);
		TEST_ASSERT(reg.Find(3)->state == zr::State::Stale);
		// a zone with no owner: an unclaimed registration (a zone whose take failed below UnitMode 2) adopts the epoch
		const zr::Key k3{24, 0};
		reg.SeedHighest(k3, 7);
		out = reg.RegisterUnclaimed(4, k3);
		TEST_ASSERT(out.state == zr::State::Owner && reg.Find(4)->epoch == 7);
		// review fix (16.10): with adoption off (world at UnitMode 2 or more) an unclaimed registration never owns a
		// zone that has an epoch: it is epoch 0, stale; with no epoch yet it is epoch 0 and the owner, as before
		const zr::Key k4{25, 0};
		reg.SeedHighest(k4, 7);
		out = reg.RegisterUnclaimed(5, k4, false);
		TEST_ASSERT(out.state == zr::State::Stale && reg.Find(5)->epoch == 0 && reg.Owner(k4) == 0);
		out = reg.Register(6, k4, 8, zr::Role::Owner); // a zone that took its epoch owns it
		TEST_ASSERT(out.state == zr::State::Owner && reg.Owner(k4) == 6);
		const zr::Key k5{26, 0};
		out = reg.RegisterUnclaimed(7, k5, false);
		TEST_ASSERT(out.state == zr::State::Owner && reg.Find(7)->epoch == 0);
	}

	// custom migration 33 makes the table (step5-plan.md 1.6: an expand entry, player DB)
	void MigrationTest()
	{
		const ManifestEntry* e   = nullptr;
		int                  top = 0;
		for (const auto& m : manifest_entries_custom) {
			top = std::max(top, m.version);
			if (m.description.find("hs_zone_owner") != std::string::npos) {
				e = &m;
			}
		}
		TEST_ASSERT(e != nullptr);
		if (!e) {
			return;
		}
		TEST_ASSERT(e->version <= top && e->version <= CUSTOM_BINARY_DATABASE_VERSION && e->version >= 33);
		TEST_ASSERT(e->phase == MigrationPhase::Expand);
		TEST_ASSERT(!e->content_schema_update);
		TEST_ASSERT_EQUALS(e->condition, std::string("empty"));
		TEST_ASSERT(e->check == std::string(hs::zone_owner::kMigrationCheck));
		TEST_ASSERT(e->sql == std::string(hs::zone_owner::kCreateSql));
	}

	// A unit that wrote a zone-owned table is fenced on the zone's epoch: it commits while the zone holds it and rolls
	// back once another host took it (zone-state.md 9.2), on a scripted DBcore.
	void UnitFenceTest()
	{
		namespace zo = hs::zone_owner;
		struct Scripted : DBcore {
			std::vector<std::string> sent;
			uint64                   row_epoch = 4;
			Scripted()
			{
				SetStatementHookForTest([this](std::string_view q) -> uint32 {
					sent.emplace_back(q);
					return 0;
				});
				SetAnswerHookForTest([this](std::string_view q) {
					DBcore::TestAnswer a;
					if (q.rfind("SELECT `epoch` FROM `hs_zone_owner`", 0) == 0) {
						a.rows.push_back({std::to_string(row_epoch)});
					}
					return a;
				});
			}
		};
		zone_owner_test::ZoneOnlyFence f;
		f.epoch   = 4;
		f.zone_id = 22;
		zone_owner_test::FenceScope on(&f);
		zo::SetThreadZone(22, 0);

		Scripted db;
		{
			hs::db::UnitScope u(db, "OP_Death", 0);
			db.QueryDatabase("REPLACE INTO `respawn_times` (id, start, duration) VALUES (1, 2, 3)");
			zo::TouchZoneTables();
			const auto o = u.Close();
			TEST_ASSERT(o.committed && o.fenced == 1);
		}
		TEST_ASSERT(std::find(db.sent.begin(), db.sent.end(), zo::CheckSql(22, 0)) != db.sent.end());
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("COMMIT"));

		// another host took the zone: the next unit that writes a zone-owned table rolls back
		db.row_epoch = 5;
		{
			hs::db::UnitScope u(db, "OP_Death", 0);
			db.QueryDatabase("REPLACE INTO `respawn_times` (id, start, duration) VALUES (1, 2, 3)");
			zo::TouchZoneTables();
			const auto o = u.Close();
			TEST_ASSERT(!o.committed && o.fence_failed);
			TEST_ASSERT(o.reason.find("the zone's epoch is 5, this zone holds 4") != std::string::npos);
		}
		TEST_ASSERT_EQUALS(db.sent.back(), std::string("ROLLBACK"));

		// a unit that touched no zone-owned table is not fenced on the zone
		{
			hs::db::UnitScope u(db, "OP_Say", 0);
			db.QueryDatabase("UPDATE `data_buckets` SET value = 1");
			const auto o = u.Close();
			TEST_ASSERT(o.committed && o.fenced == 0);
		}
		// no zone on the thread (world, a tool): TouchZoneTables adds nothing
		zo::SetThreadZone(0, 0);
		{
			hs::db::UnitScope u(db, "OP_Death", 0);
			db.QueryDatabase("REPLACE INTO `respawn_times` (id, start, duration) VALUES (1, 2, 3)");
			zo::TouchZoneTables();
			TEST_ASSERT(db.Unit().zones.empty());
			TEST_ASSERT(u.Close().committed);
		}
	}
};

class ZoneOwnerLiveTest : public Test::Suite {
public:
	static bool Enabled()
	{
		const char* v      = std::getenv("HS_TEST_DB");
		const char* schema = std::getenv("HS_TEST_DB_SCHEMA");
		if (!v || std::string(v) != "1" || !schema || !*schema || !Config) {
			std::printf("ZoneOwnerLiveTest: skipped (set HS_TEST_DB=1 and HS_TEST_DB_SCHEMA to a test schema; "
			            "utils/zone_state/smoke/s5_13_owner_db.sh does both)\n");
			return false;
		}
		return true;
	}

	ZoneOwnerLiveTest() { TEST_ADD(ZoneOwnerLiveTest::LiveTest); }

private:
	struct Conn : DBcore {
		bool Connect()
		{
			return Open(Config->DatabaseHost.c_str(), Config->DatabaseUsername.c_str(),
			            Config->DatabasePassword.c_str(), std::getenv("HS_TEST_DB_SCHEMA"), Config->DatabasePort);
		}
		std::string One(const std::string& sql)
		{
			auto r = QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return "<failed>";
			}
			auto row = r.begin();
			return row[0] ? row[0] : "<null>";
		}
	};

	void LiveTest()
	{
		namespace zo = hs::zone_owner;
		Conn a, b;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(b.Connect());
		TEST_ASSERT(a.QueryDatabase(zo::kCreateSql).Success());
		a.QueryDatabase("DELETE FROM hs_zone_owner WHERE zone_id = 9001");
#ifndef _WIN32
		const std::string t = "hs_test_s5_13_" + std::to_string(getpid());
#else
		const std::string t = "hs_test_s5_13";
#endif
		a.QueryDatabase("DROP TABLE IF EXISTS " + t);
		TEST_ASSERT(a.QueryDatabase("CREATE TABLE " + t + " (id INT PRIMARY KEY) ENGINE=InnoDB").Success());
		zo::DbConnection ca(a), cb(b);

		// take: the row is made, epoch 1, an era from the DB's clock, a live lease
		const auto first = zo::Take(ca, 9001, 0, "test-a", 3000);
		TEST_ASSERT(first.ok && first.epoch == 1);
		TEST_ASSERT(first.uid_era > 1700000000u && first.uid_era <= zo::kMaxEra);
		zo::Row     row;
		std::string error;
		TEST_ASSERT(zo::ReadRow(cb, 9001, 0, row, error) && row.live && row.host == "test-a");

		// renew as the owner
		TEST_ASSERT(zo::Renew(ca, 9001, 0, 1, "test-a", 3000).outcome == zo::RenewOutcome::Renewed);

		// a unit that wrote a zone-owned table commits at the zone's epoch
		zone_owner_test::ZoneOnlyFence f;
		f.epoch   = 1;
		f.zone_id = 9001;
		{
			zone_owner_test::FenceScope on(&f);
			zo::SetThreadZone(9001, 0);
			{
				hs::db::UnitScope u(a, "live", 0);
				a.QueryDatabase("INSERT INTO " + t + " VALUES (1)");
				zo::TouchZoneTables();
				TEST_ASSERT(u.Close().committed);
			}

			// another host takes the zone (a second process boots it): epoch 2, the old owner's renewal finds it moved
			const auto second = zo::Take(cb, 9001, 0, "test-b", 3000);
			TEST_ASSERT(second.ok && second.epoch == 2 && second.uid_era > first.uid_era);
			TEST_ASSERT(second.before.live && second.before.host == "test-a");
			const auto moved = zo::Renew(ca, 9001, 0, 1, "test-a", 3000);
			TEST_ASSERT(moved.outcome == zo::RenewOutcome::Moved && moved.row.epoch == 2 && moved.row.host == "test-b");

			// the stale epoch's unit rolls back: its row is not there
			{
				hs::db::UnitScope u(a, "live", 0);
				a.QueryDatabase("INSERT INTO " + t + " VALUES (2)");
				zo::TouchZoneTables();
				const auto o = u.Close();
				TEST_ASSERT(!o.committed && o.fence_failed);
			}
			TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id = 2"), std::string("0"));
			TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM " + t + " WHERE id = 1"), std::string("1"));
			TEST_ASSERT_EQUALS(a.One("SELECT @@in_transaction"), std::string("0"));
		}

		// lapse: a 500 ms lease not renewed is not live after 700 ms; the renewer's verdict expires it at its own clock
		TEST_ASSERT(zo::Renew(cb, 9001, 0, 2, "test-b", 500).outcome == zo::RenewOutcome::Renewed);
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		TEST_ASSERT(zo::ReadRow(cb, 9001, 0, row, error) && !row.live && row.epoch == 2);
		{
			zo::Renewer  r;
			const uint64 id = r.Add(9001, 0, 2, "test-b", 500, 1000, {});
			r.HoldRenewals(id, 5000);
			r.RenewOnce(&cb, 1600);
			TEST_ASSERT(zo::Judge(*r.Get(id), 1600) == zo::Verdict::Expired);
			TEST_ASSERT(zo::Decide(zo::Verdict::Expired, 2) == zo::Action::Stop);
			TEST_ASSERT(zo::Decide(zo::Verdict::Expired, 1) == zo::Action::WouldStop);
			// the renewer renews the owner, then finds the epoch moved by a take by hand
			r.HoldRenewals(id, 0);
			r.RenewOnce(&cb, 1700);
			TEST_ASSERT(zo::Judge(*r.Get(id), 1700) == zo::Verdict::Held && r.Get(id)->renewals == 1);
			TEST_ASSERT(a.QueryDatabase("UPDATE hs_zone_owner SET epoch = epoch + 1, host = 'by-hand' WHERE zone_id = 9001")
				.Success());
			r.RenewOnce(&cb, 1800);
			TEST_ASSERT(zo::Judge(*r.Get(id), 1800) == zo::Verdict::Moved && r.Get(id)->moved_host == "by-hand");
		}

		// release keeps the epoch; the next take is at once (no live lease)
		TEST_ASSERT(zo::Take(cb, 9001, 0, "test-c", 3000).epoch == 4);
		TEST_ASSERT(zo::Release(cb, 9001, 0, 4, "test-c", error));
		TEST_ASSERT(zo::ReadRow(cb, 9001, 0, row, error) && !row.live && row.epoch == 4);
		const auto fifth = zo::Take(ca, 9001, 0, "test-a", 3000);
		TEST_ASSERT(fifth.ok && fifth.epoch == 5 && !fifth.before.live);
		TEST_ASSERT(zo::RaiseEra(ca, 9001, 0, 5, "test-a", fifth.uid_era + 10, error));
		TEST_ASSERT_EQUALS(a.One("SELECT uid_era FROM hs_zone_owner WHERE zone_id = 9001"), std::to_string(fifth.uid_era + 10));

		// S5-13b: a lapsed lease nobody took is taken again (the statement-level lock wait parses on this server)
		TEST_ASSERT(zo::Renew(ca, 9001, 0, 5, "test-a", 500).outcome == zo::RenewOutcome::Renewed);
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		TEST_ASSERT(zo::ReadRow(cb, 9001, 0, row, error) && !row.live && row.epoch == 5);
		auto re = zo::Retake(ca, 9001, 0, 5, "test-a", 3000);
		TEST_ASSERT(re.outcome == zo::RetakeOutcome::Retaken);
		TEST_ASSERT(zo::ReadRow(cb, 9001, 0, row, error) && row.live && row.epoch == 5 && row.host == "test-a");
		// the row held locked by another session: the re-take gives up after about 1 s with an error, not a move
		TEST_ASSERT(b.QueryDatabase("START TRANSACTION").Success());
		TEST_ASSERT(b.QueryDatabase("SELECT epoch FROM hs_zone_owner WHERE zone_id = 9001 FOR UPDATE").Success());
		const auto lock_start = std::chrono::steady_clock::now();
		re = zo::Retake(ca, 9001, 0, 5, "test-a", 3000);
		const auto lock_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - lock_start).count();
		TEST_ASSERT(re.outcome == zo::RetakeOutcome::Error && re.error.find("1205") != std::string::npos);
		TEST_ASSERT(lock_ms >= 900 && lock_ms < 5000);
		TEST_ASSERT(b.QueryDatabase("ROLLBACK").Success());
		// another host took the zone: the re-take finds it moved and writes nothing
		TEST_ASSERT(zo::Take(cb, 9001, 0, "test-b", 3000).epoch == 6);
		re = zo::Retake(ca, 9001, 0, 5, "test-a", 3000);
		TEST_ASSERT(re.outcome == zo::RetakeOutcome::Moved && re.row.epoch == 6 && re.row.host == "test-b");

		TEST_ASSERT(a.QueryDatabase("DROP TABLE " + t).Success());
		a.QueryDatabase("DELETE FROM hs_zone_owner WHERE zone_id = 9001");
	}
};
