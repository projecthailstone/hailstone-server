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

// World's side of the leases (docs/server/world-ha.md 4.1-4.3, 5.4-5.8; slice W5-4b), common/hs_world_warm.h, and
// hs-control's cold-start plan (hs-control/cold_start.h).
//
// WorldClearsTest: the boot decision (cold only on the flag, --cold-start, a request or an empty cluster), the clears'
// schedule (nothing inside the grace period, even when the resync wait is over), the DB watch, the SQL (each statement
// names the temporary online table at most once; transit rows count as online), the enter-world and delete
// decisions, the intents' JSON, SQL and book, and the cold-start plan.
//
// WorldClearsLiveTest runs the SQL against MariaDB in a test schema of its own (utils/world_ha/smoke/w5_4b_db.sh):
// leases of live and dead holders, transit rows, reported characters; the bazaar link-loss rule; housekeeping; the
// cold-start request; the zone's save that keeps the mail key; the intents.

#include "common/dbcore.h"
#include "common/shareddb.h"
#include "common/eqemu_config.h"
#include "common/hs_world_warm.h"
#include "common/json/json.h"
#include "common/repositories/character_data_repository.h"
#include "cppunit/cpptest.h"
#include "hs-control/cold_start.h"

#include "fmt/format.h"

extern const EQEmuConfig* Config;

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <cstring>
#include <string>
#include <vector>

class WorldClearsTest : public Test::Suite {
public:
	WorldClearsTest()
	{
		TEST_ADD(WorldClearsTest::BootTest);
		TEST_ADD(WorldClearsTest::ColdArgTest);
		TEST_ADD(WorldClearsTest::ScheduleTest);
		TEST_ADD(WorldClearsTest::DbWatchTest);
		TEST_ADD(WorldClearsTest::ClearsSqlTest);
		TEST_ADD(WorldClearsTest::ResyncTakesTest);
		TEST_ADD(WorldClearsTest::BazaarSqlTest);
		TEST_ADD(WorldClearsTest::HousekeepingSqlTest);
		TEST_ADD(WorldClearsTest::EnterTest);
		TEST_ADD(WorldClearsTest::DeleteTest);
		TEST_ADD(WorldClearsTest::IntentsJsonTest);
		TEST_ADD(WorldClearsTest::IntentsSqlTest);
		TEST_ADD(WorldClearsTest::IntentBookTest);
		TEST_ADD(WorldClearsTest::SettingsTest);
		TEST_ADD(WorldClearsTest::ColdStartPlanTest);
	}

private:
	static bool Has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }
	static size_t Count(const std::string& s, const std::string& part)
	{
		size_t n = 0;
		for (auto at = s.find(part); at != std::string::npos; at = s.find(part, at + 1)) {
			++n;
		}
		return n;
	}

	void BootTest()
	{
		using hs::warm::BootFacts;
		using hs::warm::DecideBoot;
		BootFacts f;
		f.lease_rows          = 5;
		f.recent_zone_holders = 2;
		// the flag off: cold whatever the cluster holds (today's clears)
		TEST_ASSERT(!DecideBoot(f).warm);
		TEST_ASSERT(Has(DecideBoot(f).reason, "cluster.warm_boot is false"));

		f.warm_boot_flag = true;
		TEST_ASSERT(DecideBoot(f).warm);
		TEST_ASSERT(!DecideBoot(f).clear_merchant_temp);
		// stale leases are not looked at: a cluster with rows is warm even if every heartbeat is old (DB outage)
		f.recent_zone_holders = 0;
		TEST_ASSERT(DecideBoot(f).warm);
		// but no zone holder heartbeated in 5 minutes (a full outage): the temp merchant lists go as on a cold start
		TEST_ASSERT(DecideBoot(f).clear_merchant_temp);
		// LeaseMode 0: "no lease" would mean "offline" for players in game, so cold
		f.leases_off = true;
		TEST_ASSERT(!DecideBoot(f).warm);
		TEST_ASSERT(Has(DecideBoot(f).reason, "LeaseMode is 0"));
		f.leases_off = false;
		f.lease_rows          = 0;
		f.recent_zone_holders = 1;
		TEST_ASSERT(DecideBoot(f).warm);
		// empty: no lease row and no zone holder heartbeat in 5 minutes
		f.recent_zone_holders = 0;
		TEST_ASSERT(!DecideBoot(f).warm);
		TEST_ASSERT(Has(DecideBoot(f).reason, "empty"));
		// a read that failed is not "empty"
		f.lease_rows.reset();
		TEST_ASSERT(DecideBoot(f).warm);
		f.lease_rows = 3;
		f.recent_zone_holders.reset();
		TEST_ASSERT(DecideBoot(f).warm);

		// the command: --cold-start or a request
		f.recent_zone_holders = 3;
		f.cold_arg            = true;
		TEST_ASSERT(!DecideBoot(f).warm);
		TEST_ASSERT(Has(DecideBoot(f).reason, "--cold-start"));
		f.cold_arg       = false;
		f.cold_requested = true;
		TEST_ASSERT(!DecideBoot(f).warm);
		TEST_ASSERT(Has(DecideBoot(f).reason, "requested"));

		// the request's SQL: set, taken only when fresh, a stale one dropped
		TEST_ASSERT(Has(hs::warm::ColdRequestSetSql(), "'cold_start', 1, NOW(3)"));
		TEST_ASSERT(Has(hs::warm::ColdRequestSetSql(), "ON DUPLICATE KEY UPDATE `value` = 1"));
		TEST_ASSERT(Has(hs::warm::ColdRequestTakeSql(), "`updated_at` > NOW(3) - INTERVAL 600 SECOND"));
		TEST_ASSERT(Has(hs::warm::ColdRequestTakeSql(), "SET `value` = 0"));
		TEST_ASSERT(Has(hs::warm::ColdRequestDropSql(), "`name` = 'cold_start' AND `value` <> 0"));
		TEST_ASSERT(Has(hs::warm::RecentZoneHoldersSql(), "`kind` = 2 AND `heartbeat_at` > NOW(3) - INTERVAL 300 SECOND"));
	}

	void ColdArgTest()
	{
		char a0[] = "world", a1[] = "--cold-start", a2[] = "x:y";
		{
			char* argv[] = {a0, a1, nullptr};
			int   argc   = 2;
			TEST_ASSERT(hs::warm::TakeColdStartArg(argc, argv));
			TEST_ASSERT_EQUALS(argc, 1);
			TEST_ASSERT(argv[1] == nullptr);
		}
		{
			char* argv[] = {a0, a2, a1, nullptr};
			int   argc   = 3;
			TEST_ASSERT(hs::warm::TakeColdStartArg(argc, argv));
			TEST_ASSERT_EQUALS(argc, 2);
			TEST_ASSERT_EQUALS(std::string(argv[1]), std::string("x:y"));
		}
		{
			char* argv[] = {a0, a2, nullptr};
			int   argc   = 2;
			TEST_ASSERT(!hs::warm::TakeColdStartArg(argc, argv));
			TEST_ASSERT_EQUALS(argc, 2);
		}
	}

	void ScheduleTest()
	{
		hs::warm::ClearsSchedule s;
		TEST_ASSERT(!s.Due(100000, true));
		s.Start(1000, 15);
		TEST_ASSERT_EQUALS(s.GraceEnd(), uint64_t{16000});
		// stale leases inside the grace are kept: the wait (10 s at most) is over, the grace (15 s) is not
		TEST_ASSERT(!s.Due(11000, true));
		TEST_ASSERT(!s.GraceOver(15999));
		// the grace is over but the wait is not: not yet
		TEST_ASSERT(!s.Due(16000, false));
		TEST_ASSERT(s.Due(16000, true));
		s.Failed(16000);
		TEST_ASSERT(!s.Due(17000, true));
		TEST_ASSERT(s.Due(16000 + hs::warm::ClearsSchedule::kRetryMs, true));
		s.Done();
		TEST_ASSERT(!s.Due(100000, true));
		TEST_ASSERT(s.IsDone());
	}

	void DbWatchTest()
	{
		hs::warm::DbWatch w;
		TEST_ASSERT(!w.Quiet(1000, 0));
		w.Record(true, 1000);
		TEST_ASSERT(!w.Quiet(5000, 15000));
		TEST_ASSERT(w.Quiet(16000, 15000));
		w.Record(false, 20000); // an outage
		TEST_ASSERT(!w.Quiet(40000, 15000));
		w.Record(true, 60000);  // back: quiet only 15 s later
		TEST_ASSERT(!w.Quiet(70000, 15000));
		w.Record(true, 70000);
		TEST_ASSERT(w.Quiet(75000, 15000));
	}

	void ClearsSqlTest()
	{
		const std::vector<uint32_t> none;
		auto sql = hs::warm::PreciseClearsSql(15, none);
		TEST_ASSERT_EQUALS(sql.size(), hs::warm::PreciseClearsLabels(0).size());
		TEST_ASSERT(Has(sql.front(), "DROP TEMPORARY TABLE IF EXISTS `hs_online_now`"));
		TEST_ASSERT(Has(sql[1], "CREATE TEMPORARY TABLE `hs_online_now`"));
		TEST_ASSERT(Has(sql.back(), "DROP TEMPORARY TABLE IF EXISTS `hs_online_now`"));
		// 4.2: held by a live holder (same epoch, heartbeat within holder_dead_s), or transit not expired
		TEST_ASSERT(Has(sql[2], "h.`epoch` = c.`holder_epoch` AND h.`heartbeat_at` > NOW(3) - INTERVAL 15 SECOND"));
		TEST_ASSERT(Has(sql[2], "c.`state` = 2 AND c.`transit_until` > NOW(3)"));
		// MariaDB cannot open a temporary table twice in one statement
		for (const auto& s : sql) {
			TEST_ASSERT(Count(s, "hs_online_now") <= 1);
		}
		bool groups = false, leaders = false, raids = false, guild = false, trader = false, buyer = false;
		for (const auto& s : sql) {
			groups  = groups || Has(s, "DELETE FROM `group_id` WHERE `group_id` NOT IN");
			leaders = leaders || Has(s, "DELETE FROM `group_leaders`");
			raids   = raids || Has(s, "DELETE FROM `raid_members` WHERE `raidid` NOT IN");
			guild   = guild || Has(s, "UPDATE `guild_members` SET `online` = 0 WHERE `online` = 1");
			trader  = trader || Has(s, "DELETE FROM `trader` WHERE `char_id` NOT IN");
			buyer   = buyer || Has(s, "DELETE FROM `buyer` WHERE `char_id` NOT IN");
		}
		TEST_ASSERT(groups && leaders && raids && guild && trader && buyer);
		// no merchant clear: a cold start only
		for (const auto& s : sql) {
			TEST_ASSERT(!Has(s, "merchantlist_temp"));
		}

		// reported characters: in chunks of 1000
		std::vector<uint32_t> many;
		for (uint32_t i = 1; i <= 2500; ++i) {
			many.push_back(i);
		}
		sql = hs::warm::PreciseClearsSql(20, many);
		TEST_ASSERT_EQUALS(sql.size(), hs::warm::PreciseClearsLabels(many.size()).size());
		TEST_ASSERT(Has(sql[3], "VALUES (1),(2)"));
		TEST_ASSERT(Has(sql[5], "(2500)"));
		TEST_ASSERT(!Has(sql[6], "INSERT IGNORE"));

		hs::cluster::ZoneResync a, b;
		hs::cluster::ResyncPlayer p;
		p.char_id = 7;
		a.players.push_back(p);
		p.char_id = 3;
		a.players.push_back(p);
		p.char_id = 7;
		b.players.push_back(p);
		p.char_id = 0;
		b.players.push_back(p);
		const auto ids = hs::warm::ReportedCharIds({a, b});
		TEST_ASSERT_EQUALS(ids.size(), size_t{2});
		TEST_ASSERT_EQUALS(ids[0], 3u);
		TEST_ASSERT_EQUALS(ids[1], 7u);
		// world's own client list joins the online set (a character in game without a lease keeps its rows)
		const auto with_world = hs::warm::ReportedCharIds({a, b}, {9, 3, 0});
		TEST_ASSERT_EQUALS(with_world.size(), size_t{3});
		TEST_ASSERT_EQUALS(with_world[2], 9u);
		// housekeeping's clean-up leaves the characters world shows in a zone
		const auto left = hs::warm::Without({4, 5, 6, 5}, {5, 9});
		TEST_ASSERT_EQUALS(left.size(), size_t{2});
		TEST_ASSERT_EQUALS(left[0], 4u);
		TEST_ASSERT_EQUALS(left[1], 6u);
		TEST_ASSERT(hs::warm::Without({}, {1}).empty());
	}

	void ResyncTakesTest()
	{
		// W5-4b: a zone lists the world -> zone ops its build takes; world sends client.intent only to one that does
		hs::cluster::ZoneResync r;
		r.zone_id = 151;
		r.takes.push_back(hs::warm::op::kClientIntent);
		hs::cluster::ZoneResync back;
		std::string             error;
		TEST_ASSERT(hs::cluster::ParseResync(hs::cluster::ResyncJson(r), back, error));
		TEST_ASSERT_EQUALS(back.takes.size(), size_t{1});
		TEST_ASSERT_EQUALS(back.takes[0], std::string("client.intent"));
		// a zone built before W5-4b: no "takes", nothing taken
		hs::cluster::ZoneResync old;
		old.zone_id = 151;
		const auto old_json = hs::cluster::ResyncJson(old);
		TEST_ASSERT(!old_json.contains("takes"));
		TEST_ASSERT(hs::cluster::ParseResync(old_json, back, error));
		TEST_ASSERT(back.takes.empty());
		auto bad = old_json;
		bad["takes"] = "client.intent";
		TEST_ASSERT(!hs::cluster::ParseResync(bad, back, error));
		bad["takes"] = nlohmann::json::array({1});
		TEST_ASSERT(!hs::cluster::ParseResync(bad, back, error));
	}

	void BazaarSqlTest()
	{
		const auto sql = hs::warm::BazaarLinkLossSql(151, 0);
		TEST_ASSERT_EQUALS(sql.size(), size_t{4});
		// any lease row in any state, live or not, keeps the listing
		TEST_ASSERT(Has(sql[0], "DELETE FROM `trader` WHERE `char_zone_id` = 151 AND `char_zone_instance_id` = 0 AND "
			"`char_id` NOT IN (SELECT `character_id` FROM `hs_character_online`)"));
		TEST_ASSERT(Has(sql[3], "DELETE FROM `buyer` WHERE `char_zone_id` = 151"));
		for (const auto& s : sql) {
			TEST_ASSERT(!Has(s, "heartbeat"));
		}
	}

	void HousekeepingSqlTest()
	{
		const auto with = hs::warm::HousekeepingSelectSql(true);
		TEST_ASSERT(Has(with, "c.`state` = 2 AND c.`transit_until` < NOW(3)"));
		TEST_ASSERT(Has(with, "NOT EXISTS (SELECT 1 FROM `hs_holders` h"));
		TEST_ASSERT(Has(with, "INTERVAL 300 SECOND"));
		TEST_ASSERT(Has(with, "LIMIT 1000"));
		TEST_ASSERT(!Has(with, "FOR UPDATE"));
		const auto without = hs::warm::HousekeepingSelectSql(false);
		TEST_ASSERT(!Has(without, "hs_holders"));

		hs::warm::ExpiredLease e;
		e.character_id = 9;
		e.lease_token  = 1234;
		e.state        = 1;
		e.holder_epoch = 4;
		const auto d = hs::warm::HousekeepingDeleteSql(e, "zone-x");
		TEST_ASSERT(Has(d, "`character_id` = 9 AND `lease_token` = 1234 AND `state` = 1 AND `holder_id` = 'zone-x' AND "
			"`holder_epoch` = 4"));

		TEST_ASSERT(hs::warm::HousekeepingCleanupSql({}).empty());
		const auto c = hs::warm::HousekeepingCleanupSql({9, 10});
		TEST_ASSERT_EQUALS(c.size(), size_t{5});
		TEST_ASSERT(Has(c[0], "UPDATE `guild_members` SET `online` = 0 WHERE `online` = 1 AND `char_id` IN (9,10) AND "
			"`char_id` NOT IN (SELECT `character_id` FROM `hs_character_online`)"));
	}

	static hs::warm::LeaseRead Live(bool live)
	{
		hs::warm::LeaseRead r;
		hs::lease::Existing e;
		e.holder_id    = "zone-a";
		e.holder_epoch = 3;
		e.live         = live;
		r.row          = e;
		return r;
	}

	void EnterTest()
	{
		using hs::lease::Mode;
		using hs::warm::DecideEnter;
		using hs::warm::Enter;
		const hs::warm::LeaseRead none;
		hs::warm::LeaseRead error;
		error.error = true;
		TEST_ASSERT(DecideEnter(Mode::Enforce, none, 0, 5000) == Enter::Proceed);
		TEST_ASSERT(DecideEnter(Mode::Enforce, Live(false), 0, 5000) == Enter::Proceed); // dead holder, or transit
		TEST_ASSERT(DecideEnter(Mode::Enforce, error, 0, 5000) == Enter::Proceed);        // the zone's acquire guards
		TEST_ASSERT(DecideEnter(Mode::Off, Live(true), 9999, 5000) == Enter::Proceed);
		TEST_ASSERT(DecideEnter(Mode::Enforce, Live(true), 0, 5000) == Enter::Wait);
		TEST_ASSERT(DecideEnter(Mode::Enforce, Live(true), 4999, 5000) == Enter::Wait);
		TEST_ASSERT(DecideEnter(Mode::Enforce, Live(true), 5000, 5000) == Enter::Refuse);
		TEST_ASSERT(DecideEnter(Mode::Shadow, Live(true), 1000, 5000) == Enter::Wait);
		TEST_ASSERT(DecideEnter(Mode::Shadow, Live(true), 5000, 5000) == Enter::ProceedShadow);
		TEST_ASSERT(Has(hs::warm::kRefusalText, "still logged in elsewhere"));
	}

	void DeleteTest()
	{
		using hs::lease::Mode;
		using hs::warm::Delete;
		using hs::warm::DecideDelete;
		const hs::warm::LeaseRead none;
		hs::warm::LeaseRead error;
		error.error = true;
		TEST_ASSERT(DecideDelete(Mode::Off, Live(true)) == Delete::Allow);
		TEST_ASSERT(DecideDelete(Mode::Enforce, none) == Delete::Allow);
		TEST_ASSERT(DecideDelete(Mode::Enforce, Live(false)) == Delete::Allow);
		TEST_ASSERT(DecideDelete(Mode::Enforce, Live(true)) == Delete::Refuse);
		TEST_ASSERT(DecideDelete(Mode::Enforce, error) == Delete::Error);
		TEST_ASSERT(DecideDelete(Mode::Shadow, Live(true)) == Delete::AllowShadow);
		TEST_ASSERT(DecideDelete(Mode::Shadow, error) == Delete::Allow);
	}

	void IntentsJsonTest()
	{
		using Kind = hs::warm::Intent::Kind;
		hs::warm::ClientIntents c;
		c.character_id = 42;
		c.session_id   = 0xfedcba9876543210ull;
		c.name         = "Tester";
		hs::warm::Intent bind;
		bind.kind = Kind::Bind;
		bind.slot = 4;
		hs::warm::Intent place;
		place.kind        = Kind::Place;
		place.zone_id     = 2;
		place.instance_id = 0;
		place.x           = 1.5f;
		place.y           = -2.25f;
		place.z           = 3;
		place.heading     = 128;
		hs::warm::Intent login;
		login.kind = Kind::Login;
		c.intents  = {bind, place, login};

		const auto j = hs::warm::IntentsJson(c);
		TEST_ASSERT_EQUALS(j["op"].get<std::string>(), std::string("client.intent"));
		hs::warm::ClientIntents back;
		std::string             error;
		TEST_ASSERT(hs::warm::ParseIntents(j, back, error));
		TEST_ASSERT_EQUALS(back.character_id, 42u);
		TEST_ASSERT(back.session_id == c.session_id);
		TEST_ASSERT_EQUALS(back.name, std::string("Tester"));
		TEST_ASSERT_EQUALS(back.intents.size(), size_t{3});
		TEST_ASSERT(back.intents[0].kind == Kind::Bind && back.intents[0].slot == 4);
		TEST_ASSERT(back.intents[1].kind == Kind::Place && back.intents[1].zone_id == 2 && back.intents[1].y == -2.25f);
		TEST_ASSERT(back.intents[2].kind == Kind::Login);

		auto bad = j;
		bad["intents"][0]["slot"] = 5;
		TEST_ASSERT(!hs::warm::ParseIntents(bad, back, error));
		bad = j;
		bad["intents"][0]["kind"] = "teleport";
		TEST_ASSERT(!hs::warm::ParseIntents(bad, back, error));
		TEST_ASSERT(Has(error, "teleport"));
		bad = j;
		bad["intents"][1].erase("zone_id");
		TEST_ASSERT(!hs::warm::ParseIntents(bad, back, error));
		bad = j;
		bad["char_id"] = 0;
		TEST_ASSERT(!hs::warm::ParseIntents(bad, back, error));
		bad = j;
		bad["intents"][1]["x"] = "far";
		TEST_ASSERT(!hs::warm::ParseIntents(bad, back, error));
		bad = j;
		bad["name"] = std::string(64, 'a');
		TEST_ASSERT(!hs::warm::ParseIntents(bad, back, error));
		TEST_ASSERT(!hs::warm::ParseIntents(nlohmann::json::array(), back, error));
	}

	void IntentsSqlTest()
	{
		using Kind = hs::warm::Intent::Kind;
		hs::warm::Intent i;
		i.kind = Kind::Bind;
		i.slot = 4;
		auto s = hs::warm::IntentSql(i, 42, "Tester");
		TEST_ASSERT_EQUALS(s.size(), size_t{1});
		TEST_ASSERT(Has(s[0], "JOIN `character_bind` b ON b.`id` = cd.`id` AND b.`slot` = 4"));
		TEST_ASSERT(Has(s[0], "cd.`zone_instance` = b.`instance_id`"));
		TEST_ASSERT(Has(s[0], "WHERE cd.`id` = 42"));
		i.kind    = Kind::Zone;
		i.zone_id = 77;
		s         = hs::warm::IntentSql(i, 42, "Tester");
		TEST_ASSERT(Has(s[0], "SET `zone_id` = 77, `x` = -1, `y` = -1, `z` = -1 WHERE `id` = 42"));
		i.kind = Kind::Place;
		i.x    = std::numeric_limits<float>::quiet_NaN();
		s      = hs::warm::IntentSql(i, 42, "Tester");
		TEST_ASSERT(Has(s[0], "`x` = 0.000000"));
		i.kind = Kind::Login;
		s      = hs::warm::IntentSql(i, 42, "O\\'Brien");
		TEST_ASSERT_EQUALS(s.size(), size_t{2});
		TEST_ASSERT(Has(s[0], "DELETE FROM `group_id` WHERE `character_id` = 42 AND `name` = 'O\\'Brien'"));
		TEST_ASSERT(Has(s[1], "SET `ingame` = 1, `lfg` = 0, `lfp` = 0 WHERE `id` = 42"));
		TEST_ASSERT(Has(hs::warm::BindReadSql(42, 9), "`slot` = 0"));
	}

	void IntentBookTest()
	{
		hs::warm::IntentBook book;
		hs::warm::ClientIntents c;
		c.character_id = 5;
		c.session_id   = 100;
		c.intents.resize(1);
		book.Put(c, 1000);
		// another session's zone-in does not take them (and they are gone: that login is over)
		TEST_ASSERT(!book.Take(5, 101));
		TEST_ASSERT_EQUALS(book.Size(), size_t{0});
		book.Put(c, 1000);
		c.session_id = 200; // a newer login of the same character replaces them
		book.Put(c, 2000);
		TEST_ASSERT_EQUALS(book.Size(), size_t{1});
		TEST_ASSERT(!book.Take(6, 200));
		auto t = book.Take(5, 200);
		TEST_ASSERT(t && t->session_id == 200);
		TEST_ASSERT(!book.Take(5, 200));
		// old entries go at the next Put
		c.character_id = 7;
		book.Put(c, 3000);
		c.character_id = 8;
		book.Put(c, 3000 + hs::warm::IntentBook::kMaxAgeMs + 1);
		TEST_ASSERT_EQUALS(book.Size(), size_t{1});
	}

	void SettingsTest()
	{
		TEST_ASSERT(!hs::lease::ParseSettings(Json::Value()).warm_boot);
		Json::Value c(Json::objectValue);
		c["warm_boot"] = true;
		TEST_ASSERT(hs::lease::ParseSettings(c).warm_boot);
		c["warm_boot"] = "yes"; // not a boolean: the default
		TEST_ASSERT(!hs::lease::ParseSettings(c).warm_boot);
	}

	void ColdStartPlanTest()
	{
		namespace cs = hs::control::cold_start;
		const auto nodes = nlohmann::json::parse(R"({"nodes": [
			{"node": "m1-control", "connected": true, "compatible": true, "processes": [
				{"name": "world", "bin": "/srv/releases/abc/bin/world", "state": "running", "kind": ""},
				{"name": "hs-control", "bin": "/srv/releases/abc/bin/hs-control", "state": "running", "kind": ""}]},
			{"node": "m1-zones", "connected": true, "compatible": true, "processes": [
				{"name": "zone-1", "bin": "/srv/bin/zone", "state": "running", "kind": ""},
				{"name": "zone-2", "bin": "/srv/bin/zone", "state": "stopped", "kind": ""},
				{"name": "host-a", "bin": "/srv/bin/zone", "state": "running", "kind": "zonehost"},
				{"name": "ucs", "bin": "/srv/bin/ucs", "state": "running", "kind": ""}]},
			{"node": "gone", "connected": false, "processes": [
				{"name": "zone-9", "bin": "/srv/bin/zone", "state": "running"}]}
		]})");
		const auto plan = cs::PlanFrom(nodes);
		TEST_ASSERT_EQUALS(plan.worlds.size(), size_t{1});
		TEST_ASSERT((plan.worlds[0] == cs::Target{"m1-control", "world"}));
		TEST_ASSERT_EQUALS(plan.zones.size(), size_t{2}); // running ones only; not the disconnected node's
		TEST_ASSERT((plan.zones[0] == cs::Target{"m1-zones", "zone-1"}));
		TEST_ASSERT((plan.zones[1] == cs::Target{"m1-zones", "host-a"}));
		TEST_ASSERT(cs::PlanFrom(nlohmann::json::object()).worlds.empty());
		// the disconnected node ran a zone: its zones cannot be stopped, so the cold start is refused (without force)
		TEST_ASSERT_EQUALS(plan.unreachable.size(), size_t{1});
		TEST_ASSERT_EQUALS(plan.unreachable[0], std::string("gone"));
		// a disconnected node with no zone process does not block; one that never reported its processes does
		const auto other = cs::PlanFrom(nlohmann::json::parse(R"({"nodes": [
			{"node": "backup", "connected": false, "processes": [{"name": "restic", "bin": "/usr/bin/restic"}]},
			{"node": "old", "connected": true, "compatible": false, "processes": [{"name": "host-b", "kind": "zonehost"}]},
			{"node": "unknown", "connected": false}
		]})"));
		TEST_ASSERT_EQUALS(other.unreachable.size(), size_t{2});
		TEST_ASSERT_EQUALS(other.unreachable[0], std::string("old"));
		TEST_ASSERT_EQUALS(other.unreachable[1], std::string("unknown"));
		TEST_ASSERT(other.zones.empty());

		bool        restart = false, force = true;
		std::string error;
		TEST_ASSERT(!cs::ParseRequest(nlohmann::json::object(), restart, force, error));
		TEST_ASSERT(Has(error, "\"yes\": true"));
		TEST_ASSERT(cs::ParseRequest(nlohmann::json{{"yes", true}}, restart, force, error) && restart && !force);
		TEST_ASSERT(cs::ParseRequest(nlohmann::json{{"yes", true}, {"restart", false}}, restart, force, error) && !restart);
		TEST_ASSERT(!cs::ParseRequest(nlohmann::json{{"yes", true}, {"restart", "no"}}, restart, force, error));
		TEST_ASSERT(cs::ParseRequest(nlohmann::json{{"yes", true}, {"force", true}}, restart, force, error) && force);
		TEST_ASSERT(!cs::ParseRequest(nlohmann::json{{"yes", true}, {"force", 1}}, restart, force, error));
		TEST_ASSERT(!cs::ParseRequest(nlohmann::json{{"yes", true}, {"other", true}}, restart, force, error));
	}
};

// Against MariaDB in a test schema (utils/world_ha/smoke/w5_4b_db.sh makes it, with character_data and character_bind
// copied empty from the player schema). Registered after DbUnitFenceLiveTest: it drops and makes hs_holders and
// hs_character_online again with every column it needs, and drops its tables at the end.
class WorldClearsLiveTest : public Test::Suite {
public:
	static bool Enabled()
	{
		const char* v      = std::getenv("HS_TEST_DB");
		const char* schema = std::getenv("HS_TEST_DB_SCHEMA");
		if (!v || std::string(v) != "1" || !schema || !*schema || !Config) {
			std::printf("WorldClearsLiveTest: skipped (set HS_TEST_DB=1 and HS_TEST_DB_SCHEMA to a test schema; "
			            "utils/world_ha/smoke/w5_4b_db.sh does both)\n");
			return false;
		}
		return true;
	}

	WorldClearsLiveTest() { TEST_ADD(WorldClearsLiveTest::LiveTest); }

private:
	struct Conn : SharedDatabase {
		bool Open()
		{
			return Connect(Config->DatabaseHost, Config->DatabaseUsername, Config->DatabasePassword,
				std::getenv("HS_TEST_DB_SCHEMA"), Config->DatabasePort, "w5_4b test");
		}
		bool Run(const std::string& sql) { return QueryDatabase(sql).Success(); }
		std::string One(const std::string& sql)
		{
			auto r = QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return "<failed>";
			}
			auto row = r.begin();
			return row[0] ? row[0] : "<null>";
		}
		bool All(const std::vector<std::string>& sql)
		{
			if (!TransactionBeginStrict().Success()) {
				return false;
			}
			for (const auto& s : sql) {
				if (!QueryDatabase(s).Success()) {
					TransactionRollbackStrict();
					return false;
				}
			}
			return TransactionCommitStrict().Success();
		}
	};

	static constexpr const char* kTables[] = {
		"hs_character_online", "hs_holders", "hs_counters", "group_id", "group_leaders", "raid_members", "raid_details",
		"raid_leaders", "guild_members", "trader", "buyer", "buyer_buy_lines", "buyer_trade_items",
	};

	static bool Make(Conn& db)
	{
		for (const char* t : kTables) {
			db.Run(std::string("DROP TABLE IF EXISTS `") + t + "`");
		}
		return db.Run(hs::lease::kCreateSql) &&
			db.Run("CREATE TABLE `hs_holders` (`holder_id` varchar(64) NOT NULL, `kind` tinyint unsigned NOT NULL, "
				"`epoch` bigint unsigned NOT NULL, `started_at` datetime(3) NOT NULL, `heartbeat_at` datetime(3) NOT NULL, "
				"PRIMARY KEY (`holder_id`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `hs_counters` (`name` varchar(32) NOT NULL, `value` bigint unsigned NOT NULL DEFAULT 0, "
				"`updated_at` timestamp(3) NOT NULL DEFAULT CURRENT_TIMESTAMP(3) ON UPDATE CURRENT_TIMESTAMP(3), "
				"PRIMARY KEY (`name`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `group_id` (`group_id` int NOT NULL, `name` varchar(64) NOT NULL, `character_id` int NOT "
				"NULL DEFAULT 0, `bot_id` int NOT NULL DEFAULT 0, `merc_id` int NOT NULL DEFAULT 0) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `group_leaders` (`gid` int NOT NULL, `leadername` varchar(64) NOT NULL) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `raid_members` (`id` int NOT NULL AUTO_INCREMENT, `raidid` int NOT NULL, `charid` int NOT "
				"NULL, `name` varchar(64) NOT NULL, PRIMARY KEY (`id`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `raid_details` (`raidid` int NOT NULL, PRIMARY KEY (`raidid`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `raid_leaders` (`gid` int NOT NULL, `rid` int NOT NULL) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `guild_members` (`char_id` int NOT NULL, `guild_id` int NOT NULL, `online` tinyint NOT "
				"NULL DEFAULT 0, PRIMARY KEY (`char_id`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `trader` (`id` int NOT NULL AUTO_INCREMENT, `char_id` int NOT NULL, `char_zone_id` int NOT "
				"NULL, `char_zone_instance_id` int NOT NULL, PRIMARY KEY (`id`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `buyer` (`id` int NOT NULL, `char_id` int NOT NULL, `char_zone_id` int NOT NULL, "
				"`char_zone_instance_id` int NOT NULL, PRIMARY KEY (`id`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `buyer_buy_lines` (`id` int NOT NULL, `buyer_id` int NOT NULL, `char_id` int NOT NULL, "
				"PRIMARY KEY (`id`)) ENGINE=InnoDB") &&
			db.Run("CREATE TABLE `buyer_trade_items` (`id` int NOT NULL, `buyer_buy_lines_id` int NOT NULL, PRIMARY KEY "
				"(`id`)) ENGINE=InnoDB");
	}

	// A held lease of `holder` (epoch 5) or a transit row ending `transit_s` from now (negative: expired).
	static bool Held(Conn& db, uint32_t c, const char* holder, uint64_t epoch = 5)
	{
		return db.Run(fmt::format(
			"INSERT INTO hs_character_online (character_id, account_id, state, holder_id, holder_epoch, lease_token, zone_id, "
			"instance_id, session_id, acquired_at, updated_at) VALUES ({0}, {0}, 1, '{1}', {2}, {3}, 151, 0, 1, NOW(3), "
			"NOW(3))", c, holder, epoch, 1000 + c));
	}
	static bool Transit(Conn& db, uint32_t c, int transit_s)
	{
		return db.Run(fmt::format(
			"INSERT INTO hs_character_online (character_id, account_id, state, holder_id, holder_epoch, lease_token, zone_id, "
			"instance_id, session_id, transit_until, acquired_at, updated_at) VALUES ({0}, {0}, 2, 'zone-live', 5, {1}, 2, 0, "
			"1, NOW(3) + INTERVAL {2} SECOND, NOW(3), NOW(3))", c, 1000 + c, transit_s));
	}
	// Every character 1-9 in a group of its own (group id 100 + c), a raid of its own (200 + c), a guild row (online), a
	// trader row and a buyer with a line and an item, all in the bazaar (151, 0).
	static bool Rows(Conn& db, uint32_t c)
	{
		return db.Run(fmt::format("INSERT INTO group_id VALUES ({0}, 'c{1}', {1}, 0, 0)", 100 + c, c)) &&
			db.Run(fmt::format("INSERT INTO group_leaders VALUES ({0}, 'c{1}')", 100 + c, c)) &&
			db.Run(fmt::format("INSERT INTO raid_members (raidid, charid, name) VALUES ({0}, {1}, 'c{1}')", 200 + c, c)) &&
			db.Run(fmt::format("INSERT INTO raid_details VALUES ({})", 200 + c)) &&
			db.Run(fmt::format("INSERT INTO raid_leaders VALUES (0, {})", 200 + c)) &&
			db.Run(fmt::format("INSERT INTO guild_members VALUES ({}, 1, 1)", c)) &&
			db.Run(fmt::format("INSERT INTO trader (char_id, char_zone_id, char_zone_instance_id) VALUES ({}, 151, 0)", c)) &&
			db.Run(fmt::format("INSERT INTO buyer VALUES ({0}, {0}, 151, 0)", c)) &&
			db.Run(fmt::format("INSERT INTO buyer_buy_lines VALUES ({0}, {0}, {0})", c)) &&
			db.Run(fmt::format("INSERT INTO buyer_trade_items VALUES ({0}, {0})", c));
	}
	// Which characters 1-9 still have each kind of row, as "group/raid/guild/trader/buyer" digit strings.
	static std::string Left(Conn& db, const char* sql)
	{
		auto r = db.QueryDatabase(sql);
		std::string out;
		for (auto row : r) {
			out += row[0] ? row[0] : "?";
		}
		return out;
	}
	static std::string State(Conn& db)
	{
		return Left(db, "SELECT character_id FROM group_id ORDER BY character_id") + "/" +
			Left(db, "SELECT charid FROM raid_members ORDER BY charid") + "/" +
			Left(db, "SELECT char_id FROM guild_members WHERE online = 1 ORDER BY char_id") + "/" +
			Left(db, "SELECT char_id FROM trader ORDER BY char_id") + "/" +
			Left(db, "SELECT char_id FROM buyer ORDER BY char_id");
	}

	void LiveTest()
	{
		Conn db;
		TEST_ASSERT(db.Open());
		TEST_ASSERT(Make(db));

		// holders: zone-live heartbeated now; zone-recent 10 s ago (inside holder_dead_s 15: still online); zone-stale
		// 20 s ago; zone-old 10 minutes ago; zone-new restarted with epoch 6 now (its epoch-5 leases are dead)
		TEST_ASSERT(db.Run("INSERT INTO hs_holders VALUES "
			"('zone-live', 2, 5, NOW(3), NOW(3)), ('zone-recent', 2, 5, NOW(3), NOW(3) - INTERVAL 10 SECOND), "
			"('zone-stale', 2, 5, NOW(3), NOW(3) - INTERVAL 20 SECOND), "
			"('zone-old', 2, 5, NOW(3) - INTERVAL 1 HOUR, NOW(3) - INTERVAL 600 SECOND), "
			"('zone-new', 2, 6, NOW(3) - INTERVAL 400 SECOND, NOW(3))"));
		for (uint32_t c = 1; c <= 9; ++c) {
			TEST_ASSERT(Rows(db, c));
		}
		// 1 live, 2 inside the grace's 15 s, 3 stale, 4 transit, 5 transit expired, 6 reported only, 7 no row, 8 old
		// holder, 9 a restarted holder's old epoch
		TEST_ASSERT(Held(db, 1, "zone-live"));
		TEST_ASSERT(Held(db, 2, "zone-recent"));
		TEST_ASSERT(Held(db, 3, "zone-stale"));
		TEST_ASSERT(Transit(db, 4, 30));
		TEST_ASSERT(Transit(db, 5, -5));
		TEST_ASSERT(Held(db, 8, "zone-old"));
		TEST_ASSERT(Held(db, 9, "zone-new", 5));
		// character 3 is grouped with 1: the group stays (one player online), with both rows
		TEST_ASSERT(db.Run("UPDATE group_id SET group_id = 101 WHERE character_id = 3"));

		// boot facts
		TEST_ASSERT_EQUALS(db.One(hs::warm::LeaseRowsSql()), std::string("7"));
		TEST_ASSERT_EQUALS(db.One(hs::warm::RecentZoneHoldersSql()), std::string("4"));

		// the bazaar's link lost: rows of characters with no lease row at all go (6, 7), whatever the others' liveness
		TEST_ASSERT(db.All(hs::warm::BazaarLinkLossSql(151, 0)));
		TEST_ASSERT_EQUALS(Left(db, "SELECT char_id FROM trader ORDER BY char_id"), std::string("1234589"));
		TEST_ASSERT_EQUALS(Left(db, "SELECT char_id FROM buyer ORDER BY char_id"), std::string("1234589"));
		TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM buyer_buy_lines"), std::string("7"));
		TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM buyer_trade_items"), std::string("7"));
		// rows of another zone are not touched
		TEST_ASSERT(db.Run("INSERT INTO trader (char_id, char_zone_id, char_zone_instance_id) VALUES (7, 202, 0)"));
		TEST_ASSERT(db.All(hs::warm::BazaarLinkLossSql(151, 0)));
		TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM trader WHERE char_id = 7"), std::string("1"));
		TEST_ASSERT(db.Run("DELETE FROM trader WHERE char_id = 7"));
		for (uint32_t c : {6u, 7u}) {
			TEST_ASSERT(db.Run(fmt::format("INSERT INTO trader (char_id, char_zone_id, char_zone_instance_id) VALUES ({}, 151, 0)", c)));
			TEST_ASSERT(db.Run(fmt::format("INSERT INTO buyer VALUES ({0}, {0}, 151, 0)", c)));
			TEST_ASSERT(db.Run(fmt::format("INSERT INTO buyer_buy_lines VALUES ({0}, {0}, {0})", c)));
			TEST_ASSERT(db.Run(fmt::format("INSERT INTO buyer_trade_items VALUES ({0}, {0})", c)));
		}

		// the precise clears: online = 1 (live), 2 (inside holder_dead_s), 4 (transit), 6 (reported); 3's group stays
		// with 1 (one player of it online)
		TEST_ASSERT(db.All(hs::warm::PreciseClearsSql(15, {6})));
		TEST_ASSERT_EQUALS(State(db), std::string("12346/1246/1246/1246/1246"));
		TEST_ASSERT_EQUALS(Left(db, "SELECT gid FROM group_leaders ORDER BY gid"), std::string("101102104106"));
		TEST_ASSERT_EQUALS(Left(db, "SELECT raidid FROM raid_details ORDER BY raidid"), std::string("201202204206"));
		TEST_ASSERT_EQUALS(Left(db, "SELECT rid FROM raid_leaders ORDER BY rid"), std::string("201202204206"));
		TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM buyer_buy_lines"), std::string("4"));
		TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM buyer_trade_items"), std::string("4"));
		// the temporary table is gone and the leases are untouched
		TEST_ASSERT(!db.Run("SELECT 1 FROM hs_online_now"));
		TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM hs_character_online"), std::string("7"));
		// no one online: everything goes (a cold start's result)
		{
			Conn other;
			TEST_ASSERT(other.Open());
			TEST_ASSERT(other.Run("RENAME TABLE hs_character_online TO hs_w5_4b_leases"));
			TEST_ASSERT(other.Run(hs::lease::kCreateSql));
			TEST_ASSERT(other.All(hs::warm::PreciseClearsSql(15, {})));
			TEST_ASSERT_EQUALS(State(other), std::string("////"));
			TEST_ASSERT(other.Run("DROP TABLE hs_character_online"));
			TEST_ASSERT(other.Run("RENAME TABLE hs_w5_4b_leases TO hs_character_online"));
		}

		// housekeeping: transit 5 expired; 8's holder dead for 600 s; 9's holder restarted 400 s ago with another epoch.
		// 3's holder is dead for only 20 s: kept. Without dead holders (DB not quiet) only the transit row.
		for (uint32_t c = 1; c <= 9; ++c) {
			db.Run(fmt::format("INSERT IGNORE INTO guild_members VALUES ({}, 1, 1)", c));
			db.Run(fmt::format("UPDATE guild_members SET online = 1 WHERE char_id = {}", c));
		}
		TEST_ASSERT_EQUALS(Left(db, hs::warm::HousekeepingSelectSql(false).c_str()), std::string("5"));
		auto r = db.QueryDatabase(hs::warm::HousekeepingSelectSql(true));
		TEST_ASSERT(r.Success());
		std::vector<hs::warm::ExpiredLease> expired;
		for (auto row : r) {
			hs::warm::ExpiredLease e;
			e.character_id = static_cast<uint32_t>(std::strtoul(row[0], nullptr, 10));
			e.lease_token  = std::strtoull(row[1], nullptr, 10);
			e.state        = static_cast<uint8_t>(std::strtoul(row[2], nullptr, 10));
			e.holder_id    = row[3];
			e.holder_epoch = std::strtoull(row[4], nullptr, 10);
			expired.push_back(e);
		}
		TEST_ASSERT_EQUALS(expired.size(), size_t{3});
		TEST_ASSERT(expired.size() == 3 && expired[0].character_id == 5 && expired[1].character_id == 8 &&
			expired[2].character_id == 9);
		// 9 is taken again before the delete: its new lease survives, and so do its rows
		TEST_ASSERT(db.Run("UPDATE hs_character_online SET holder_id = 'zone-new', holder_epoch = 6, lease_token = 77 "
			"WHERE character_id = 9"));
		std::vector<std::string> sql;
		for (const auto& e : expired) {
			sql.push_back(hs::warm::HousekeepingDeleteSql(e, e.holder_id));
		}
		for (const auto& s : hs::warm::HousekeepingCleanupSql({5, 8, 9})) {
			sql.push_back(s);
		}
		TEST_ASSERT(db.All(sql));
		TEST_ASSERT_EQUALS(Left(db, "SELECT character_id FROM hs_character_online ORDER BY character_id"), std::string("12349"));
		TEST_ASSERT_EQUALS(Left(db, "SELECT char_id FROM guild_members WHERE online = 1 ORDER BY char_id"), std::string("1234679"));

		// the cold-start request: taken once while fresh; a stale one is dropped, not taken
		TEST_ASSERT(db.Run(hs::warm::ColdRequestSetSql()));
		TEST_ASSERT(db.QueryDatabase(hs::warm::ColdRequestTakeSql()).RowsAffected() == 1);
		TEST_ASSERT(db.QueryDatabase(hs::warm::ColdRequestTakeSql()).RowsAffected() == 0);
		TEST_ASSERT(db.Run(hs::warm::ColdRequestSetSql()));
		TEST_ASSERT(db.Run("UPDATE hs_counters SET updated_at = NOW(3) - INTERVAL 700 SECOND WHERE name = 'cold_start'"));
		TEST_ASSERT(db.QueryDatabase(hs::warm::ColdRequestTakeSql()).RowsAffected() == 0);
		TEST_ASSERT(db.QueryDatabase(hs::warm::ColdRequestDropSql()).RowsAffected() == 1);
		TEST_ASSERT_EQUALS(db.One("SELECT value FROM hs_counters WHERE name = 'cold_start'"), std::string("0"));

		// the enter-world read: live, dead, none
		auto live = hs::warm::ReadLease(db, 1, 15);
		TEST_ASSERT(!live.error && live.Live() && live.row->holder_id == "zone-live");
		auto dead = hs::warm::ReadLease(db, 3, 15, true);
		TEST_ASSERT(!dead.error && dead.row && !dead.Live());
		auto none = hs::warm::ReadLease(db, 7, 15);
		TEST_ASSERT(!none.error && !none.row);

		// the zone's save keeps world's mail key; the intents move the character (character_data and character_bind are
		// the player schema's, copied empty by the script)
		if (db.One("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name IN "
			"('character_data', 'character_bind')") == "2") {
			db.Run("DELETE FROM character_data WHERE id = 990001");
			db.Run("DELETE FROM character_bind WHERE id = 990001");
			auto e      = CharacterDataRepository::NewEntity();
			e.id        = 990001;
			e.name      = "Wfourbtest";
			e.zone_id   = 2;
			e.mailkey   = "OLDKEY";
			e.level     = 10;
			TEST_ASSERT(CharacterDataRepository::SaveKeepingMailKey(db, e)); // a new row: written with its key
			TEST_ASSERT_EQUALS(db.One("SELECT mailkey FROM character_data WHERE id = 990001"), std::string("OLDKEY"));
			db.SetMailKey(990001, 0, 0xABCD); // world at OP_EnterWorld
			const auto world_key = db.One("SELECT mailkey FROM character_data WHERE id = 990001");
			TEST_ASSERT(world_key != "OLDKEY" && world_key.find("ABCD") != std::string::npos);
			e.level = 11; // the old session's last save, still holding the old key
			TEST_ASSERT(CharacterDataRepository::SaveKeepingMailKey(db, e));
			TEST_ASSERT_EQUALS(db.One("SELECT level FROM character_data WHERE id = 990001"), std::string("11"));
			TEST_ASSERT_EQUALS(db.One("SELECT mailkey FROM character_data WHERE id = 990001"), world_key);
			TEST_ASSERT(CharacterDataRepository::SaveKeepingMailKey(db, e)); // nothing changed: still a success

			TEST_ASSERT(db.Run("INSERT INTO character_bind (id, slot, zone_id, instance_id, x, y, z, heading) VALUES "
				"(990001, 4, 29, 0, 10, 20, 30, 64)"));
			TEST_ASSERT(db.One(hs::warm::BindReadSql(990001, 4)) == "29");
			hs::warm::Intent home;
			home.kind = hs::warm::Intent::Kind::Bind;
			home.slot = 4;
			hs::warm::Intent login;
			login.kind = hs::warm::Intent::Kind::Login;
			TEST_ASSERT(db.Run("INSERT INTO group_id VALUES (555, 'Wfourbtest', 990001, 0, 0)"));
			std::vector<std::string> intent_sql;
			for (const auto& i : {home, login}) {
				for (const auto& s : hs::warm::IntentSql(i, 990001, "Wfourbtest")) {
					intent_sql.push_back(s);
				}
			}
			TEST_ASSERT(db.All(intent_sql));
			TEST_ASSERT_EQUALS(db.One("SELECT CONCAT(zone_id, ',', ROUND(x), ',', ROUND(y), ',', ingame) FROM character_data "
				"WHERE id = 990001"), std::string("29,10,20,1"));
			TEST_ASSERT_EQUALS(db.One("SELECT COUNT(*) FROM group_id WHERE character_id = 990001"), std::string("0"));
			TEST_ASSERT_EQUALS(db.One("SELECT mailkey FROM character_data WHERE id = 990001"), world_key);
			db.Run("DELETE FROM character_data WHERE id = 990001");
			db.Run("DELETE FROM character_bind WHERE id = 990001");
		}
		else {
			std::printf("WorldClearsLiveTest: character_data/character_bind not in the test schema: mail key and intent "
			            "checks skipped\n");
		}

		for (const char* t : kTables) {
			db.Run(std::string("DROP TABLE IF EXISTS `") + t + "`");
		}
	}
};
