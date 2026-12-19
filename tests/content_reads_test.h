#pragma once

// Slice D5-13 (docs/server/hot-patch-ops.md 12.7): content reads through a content-only user or a replica.
// GTID positions (common/database/gtid_pos), the settings and credentials, which statements the content reader may
// answer, the GTID wait's steps, the reader's grants, the Router through DBcore's statement hooks (no server), the
// zone's re-read gate, ServerOP_HsContentInvalidate format 2 and content.published's "gtid". The live part (a
// content-only user on the test server, a lagging replica container) is utils/db/d5_13_content_reads.sh.

#include "common/database/content_reads.h"
#include "common/database/db_roles.h"
#include "common/database/gtid_pos.h"
#include "common/database_schema.h"
#include "common/dbcore.h"
#include "common/content_changes.h"
#include "common/hs_db_unit.h"
#include "common/servertalk.h"
#include "common/hs_content_invalidate.h"
#include "common/hs_control_protocol.h"
#include "common/json/json.h"
#include "common/json/json.hpp"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

class ContentReadsTest : public Test::Suite {
public:
	ContentReadsTest()
	{
		TEST_ADD(ContentReadsTest::GtidParseTest);
		TEST_ADD(ContentReadsTest::GtidMergeTest);
		TEST_ADD(ContentReadsTest::SettingsTest);
		TEST_ADD(ContentReadsTest::CredentialsTest);
		TEST_ADD(ContentReadsTest::EligibleTest);
		TEST_ADD(ContentReadsTest::TransactionTest);
		TEST_ADD(ContentReadsTest::ErrorKindsTest);
		TEST_ADD(ContentReadsTest::ShapeTest);
		TEST_ADD(ContentReadsTest::ReaderTablesTest);
		TEST_ADD(ContentReadsTest::GrantSqlTest);
		TEST_ADD(ContentReadsTest::WaitStepTest);
		TEST_ADD(ContentReadsTest::RouterCheckTest);
		TEST_ADD(ContentReadsTest::RouterPinnedTest);
		TEST_ADD(ContentReadsTest::RouterDownTest);
		TEST_ADD(ContentReadsTest::RouterOffTest);
		TEST_ADD(ContentReadsTest::GateTest);
		TEST_ADD(ContentReadsTest::InvalidateGtidTest);
		TEST_ADD(ContentReadsTest::PublishedGtidTest);
		TEST_ADD(ContentReadsTest::RouterUnitTest);
		TEST_ADD(ContentReadsTest::RouterDryRunTest);
		TEST_ADD(ContentReadsTest::RouterHoldTest);
		TEST_ADD(ContentReadsTest::GateHoldTest);
		TEST_ADD(ContentReadsTest::GateIncompleteTest);
		TEST_ADD(ContentReadsTest::FeedNoticeTest);
		TEST_ADD(ContentReadsTest::RouterReconnectTest);
		TEST_ADD(ContentReadsTest::ServertalkGtidTest);
		TEST_ADD(ContentReadsTest::MergePendingGtidTest);
	}

private:
	// A DBcore with no server: each statement is recorded, and `fail` says which error number it gets (0: success).
	struct Fake {
		std::vector<std::string>                       sent;
		std::function<uint32_t(const std::string&)>    fail = [](const std::string&) { return 0u; };

		void Hook(DBcore& db)
		{
			db.SetStatementHookForTest([this](std::string_view sql) {
				sent.emplace_back(sql);
				return fail(std::string(sql));
			});
		}
		size_t Count(const std::string& needle) const
		{
			return std::count_if(sent.begin(), sent.end(), [&](const std::string& s) {
				return s.find(needle) != std::string::npos;
			});
		}
	};

	static Json::Value JsonOf(const std::string& text)
	{
		Json::Value        v;
		std::istringstream in(text);
		in >> v;
		return v;
	}

	void GtidParseTest()
	{
		namespace gt = hs::db::gtid;
		std::vector<gt::Gtid> g;
		TEST_ASSERT(gt::Parse("", g) && g.empty());
		TEST_ASSERT(gt::Parse("0-1-4711", g));
		TEST_ASSERT_EQUALS(g.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(g[0].domain, 0u);
		TEST_ASSERT_EQUALS(g[0].server, 1u);
		TEST_ASSERT_EQUALS(g[0].seq, static_cast<uint64_t>(4711));
		TEST_ASSERT(gt::Parse(" 1-2-9 , 0-1-18446744073709551615 ", g));
		TEST_ASSERT_EQUALS(g.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(gt::Format(g), std::string("0-1-18446744073709551615,1-2-9"));
		for (const char* bad : {"0-1", "0-1-2-3", "a-1-2", "0-1-2,", ",0-1-2", "0-1-2,0-3-4", "0--2", "-1-2", "0-1-2;DROP",
		                        "0-1-18446744073709551616", "0-4294967296-1"}) {
			TEST_ASSERT(!gt::Valid(bad));
		}
		TEST_ASSERT(!gt::Valid(std::string(gt::kMaxText + 1, '1')));
	}

	void GtidMergeTest()
	{
		namespace gt = hs::db::gtid;
		TEST_ASSERT_EQUALS(gt::Merge("", ""), std::string(""));
		TEST_ASSERT_EQUALS(gt::Merge("0-1-5", ""), std::string("0-1-5"));
		TEST_ASSERT_EQUALS(gt::Merge("0-1-5", "0-2-7"), std::string("0-2-7"));
		TEST_ASSERT_EQUALS(gt::Merge("0-1-9", "0-2-7"), std::string("0-1-9"));
		TEST_ASSERT_EQUALS(gt::Merge("1-1-3,0-1-9", "0-1-10,2-5-1"), std::string("0-1-10,1-1-3,2-5-1"));
		// an invalid side counts as empty
		TEST_ASSERT_EQUALS(gt::Merge("junk", "0-1-2"), std::string("0-1-2"));
	}

	void SettingsTest()
	{
		namespace cr = hs::db::content_reads;
		cr::Settings             s;
		std::vector<std::string> problems;
		cr::ParseSettings(Json::Value(), s, problems);
		TEST_ASSERT(s.mode == cr::Mode::Off && problems.empty());
		TEST_ASSERT_EQUALS(s.credentials_file, std::string("content-reads.json"));
		TEST_ASSERT_EQUALS(s.gtid_wait_ms, 5000u);
		TEST_ASSERT_EQUALS(s.gtid_poll_ms, 20u);

		cr::ParseSettings(JsonOf(R"({"mode": "replica", "credentials_file": "/etc/hs/r.json", "gtid_wait_ms": 3000,
		                             "gtid_poll_ms": 50})"), s, problems);
		TEST_ASSERT(s.mode == cr::Mode::Replica && problems.empty());
		TEST_ASSERT_EQUALS(s.credentials_file, std::string("/etc/hs/r.json"));
		TEST_ASSERT_EQUALS(s.gtid_wait_ms, 3000u);
		TEST_ASSERT_EQUALS(s.gtid_poll_ms, 50u);

		cr::ParseSettings(JsonOf(R"({"mode": "check"})"), s, problems);
		TEST_ASSERT(s.mode == cr::Mode::Check && problems.empty());

		// bad values: named, defaults kept, an unknown mode stays off
		cr::ParseSettings(JsonOf(R"({"mode": "replicas", "gtid_wait_ms": 99, "gtid_poll_ms": "x", "credentials_file": ""})"),
		                  s, problems);
		TEST_ASSERT(s.mode == cr::Mode::Off);
		TEST_ASSERT_EQUALS(problems.size(), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(s.gtid_wait_ms, 5000u);
		TEST_ASSERT_EQUALS(s.gtid_poll_ms, 20u);
		TEST_ASSERT_EQUALS(s.credentials_file, std::string("content-reads.json"));
		problems.clear();
		cr::ParseSettings(JsonOf("[1]"), s, problems);
		TEST_ASSERT(s.mode == cr::Mode::Off && problems.size() == 1);
	}

	void CredentialsTest()
	{
		namespace cr = hs::db::content_reads;
		cr::Credentials c;
		std::string     error;
		TEST_ASSERT(cr::ParseCredentials(R"({"user": "hs_content_ro", "password": "abc"})", c, error));
		TEST_ASSERT_EQUALS(c.user, std::string("hs_content_ro"));
		TEST_ASSERT(c.host.empty() && c.port == 0 && c.database.empty());
		TEST_ASSERT(cr::ParseCredentials(
			R"({"user": "u", "password": "p", "host": "hs-replica", "port": 3307, "database": "peq"})", c, error
		));
		TEST_ASSERT_EQUALS(c.host, std::string("hs-replica"));
		TEST_ASSERT_EQUALS(c.port, 3307u);
		TEST_ASSERT_EQUALS(c.database, std::string("peq"));
		TEST_ASSERT(!cr::ParseCredentials(R"({"user": "u"})", c, error));
		TEST_ASSERT(!cr::ParseCredentials(R"({"user": "u", "password": "p", "port": 70000})", c, error));
		TEST_ASSERT(!cr::ParseCredentials(R"({"user": "u", "password": "p", "host": 5})", c, error));
		TEST_ASSERT(!cr::ParseCredentials("nope", c, error));
		TEST_ASSERT(!cr::LoadCredentials("/nonexistent/content-reads.json", c, error));
		TEST_ASSERT(error.empty()); // missing is not an error text
	}

	void EligibleTest()
	{
		using hs::db::content_reads::ReaderEligible;
		TEST_ASSERT(ReaderEligible("SELECT * FROM zone WHERE short_name = 'qeynos'"));
		TEST_ASSERT(ReaderEligible("  /* c */ select id from npc_types"));
		TEST_ASSERT(ReaderEligible("(SELECT 1 FROM items) UNION (SELECT 2 FROM items)"));
		TEST_ASSERT(ReaderEligible("WITH x AS (SELECT 1) SELECT * FROM x"));
		TEST_ASSERT(ReaderEligible("-- note\nSELECT 1"));
		// not plain reads
		TEST_ASSERT(!ReaderEligible("UPDATE zone SET x = 1"));
		TEST_ASSERT(!ReaderEligible("INSERT INTO zone VALUES (1)"));
		TEST_ASSERT(!ReaderEligible("SELECT * FROM zone FOR UPDATE"));
		TEST_ASSERT(!ReaderEligible("SELECT * FROM zone LOCK IN SHARE MODE"));
		TEST_ASSERT(!ReaderEligible("SHOW TABLES LIKE 'zone'"));
		TEST_ASSERT(!ReaderEligible("DESCRIBE zone"));
		TEST_ASSERT(!ReaderEligible("SET NAMES utf8"));
		TEST_ASSERT(!ReaderEligible("START TRANSACTION"));
		TEST_ASSERT(!ReaderEligible(""));
		// the privileges filter these, and session state
		TEST_ASSERT(!ReaderEligible("SELECT TABLE_NAME FROM information_schema.TABLES"));
		TEST_ASSERT(!ReaderEligible("SELECT LAST_INSERT_ID()"));
		TEST_ASSERT(!ReaderEligible("SELECT @@global.gtid_binlog_pos"));
		TEST_ASSERT(!ReaderEligible("SELECT @x := 1"));
		TEST_ASSERT(!ReaderEligible("SELECT GET_LOCK('a', 1)"));
		TEST_ASSERT(!ReaderEligible("SELECT FOUND_ROWS()"));
		TEST_ASSERT(!ReaderEligible("SELECT NEXTVAL(s)"));
		TEST_ASSERT(!ReaderEligible("SELECT MASTER_GTID_WAIT('0-1-1', 0)"));
		TEST_ASSERT(!ReaderEligible("SELECT * FROM zone INTO OUTFILE '/tmp/x'"));
		// a comment hides nothing it should not
		TEST_ASSERT(ReaderEligible("SELECT 1 /* last_insert_id */"));
	}

	void TransactionTest()
	{
		using namespace hs::db::content_reads;
		TEST_ASSERT(TransactionEffect("START TRANSACTION") == Txn::Begin);
		TEST_ASSERT(TransactionEffect("start transaction read only") == Txn::Begin);
		TEST_ASSERT(TransactionEffect("BEGIN") == Txn::Begin);
		TEST_ASSERT(TransactionEffect("BEGIN WORK") == Txn::Begin);
		TEST_ASSERT(TransactionEffect("SET autocommit=0") == Txn::Begin);
		TEST_ASSERT(TransactionEffect("SET SESSION autocommit = 0") == Txn::Begin);
		TEST_ASSERT(TransactionEffect("SET autocommit = 1") == Txn::End);
		TEST_ASSERT(TransactionEffect("COMMIT") == Txn::End);
		TEST_ASSERT(TransactionEffect("ROLLBACK") == Txn::End);
		TEST_ASSERT(TransactionEffect("ROLLBACK TO SAVEPOINT a") == Txn::None);
		TEST_ASSERT(TransactionEffect("ALTER TABLE zone ADD x INT") == Txn::End);
		TEST_ASSERT(TransactionEffect("SELECT 1") == Txn::None);
		TEST_ASSERT(TransactionEffect("SET NAMES utf8") == Txn::None);
		TEST_ASSERT(TransactionEffect("") == Txn::None);
	}

	void ErrorKindsTest()
	{
		using namespace hs::db::content_reads;
		for (uint32_t e : {1044u, 1045u, 1142u, 1143u, 1227u, 1290u, 1370u, 1792u}) {
			TEST_ASSERT(IsRefusal(e));
		}
		for (uint32_t e : {0u, 1064u, 1146u, 2006u, 2013u}) {
			TEST_ASSERT(!IsRefusal(e));
		}
		TEST_ASSERT(IsConnectionError(2006) && IsConnectionError(2013) && IsConnectionError(2003));
		TEST_ASSERT(!IsConnectionError(1142) && !IsConnectionError(0));
		TEST_ASSERT(ProbeFromAnswer("0") == Probe::Reached);
		TEST_ASSERT(ProbeFromAnswer("-1") == Probe::NotYet);
		TEST_ASSERT(ProbeFromAnswer(nullptr) == Probe::Failed);
		TEST_ASSERT(ProbeFromAnswer("1") == Probe::Failed);
	}

	void ShapeTest()
	{
		using hs::db::content_reads::QueryShape;
		TEST_ASSERT_EQUALS(
			QueryShape("SELECT  *\n FROM account WHERE id = 42 AND name = 'Bob''s'"),
			std::string("SELECT * FROM account WHERE id = ? AND name = ?")
		);
		TEST_ASSERT_EQUALS(QueryShape("SELECT * FROM t WHERE id IN (1, 2, 3, -4)"), std::string("SELECT * FROM t WHERE id IN (?)"));
		TEST_ASSERT_EQUALS(QueryShape("SELECT x2 FROM `t1` WHERE a = 1.5"), std::string("SELECT x2 FROM `t1` WHERE a = ?"));
		TEST_ASSERT_EQUALS(QueryShape("SELECT * FROM t WHERE s = \"a\\\"b\""), std::string("SELECT * FROM t WHERE s = ?"));
		TEST_ASSERT_EQUALS(QueryShape("SELECT a-1 FROM t"), std::string("SELECT a-? FROM t"));
		// two queries of one shape give one shape
		TEST_ASSERT_EQUALS(QueryShape("SELECT * FROM bot_data WHERE bot_id = 7"), QueryShape("SELECT * FROM bot_data WHERE bot_id = 12345"));
		TEST_ASSERT(QueryShape(std::string(1000, 'x'), 50).size() <= 53);
	}

	void ReaderTablesTest()
	{
		const auto& t = hs::db::content_reads::ReaderTables();
		TEST_ASSERT(std::is_sorted(t.begin(), t.end()));
		TEST_ASSERT(std::adjacent_find(t.begin(), t.end()) == t.end());
		const auto has = [&](const char* name) { return std::binary_search(t.begin(), t.end(), std::string(name)); };
		for (const auto& c : DatabaseSchema::GetContentTables()) {
			TEST_ASSERT(has(c.c_str()));
		}
		for (const char* c : {"quest_scripts", "hs_quest", "hs_quest_published", "hs_client_policy", "hs_change_sets",
		                      "hs_content_meta", "hs_content_feed", "hs_content_holds", "hs_fellowship_kits",
		                      "bot_spells_entries"}) {
			TEST_ASSERT(has(c));
		}
		// nothing a player owns, and no runtime or logs table (those are another schema's, and change all the time)
		for (const char* c : {"account", "character_data", "inventory", "bot_data", "data_buckets", "hs_audit_log"}) {
			TEST_ASSERT(!has(c));
		}
		for (const auto& name : t) {
			TEST_ASSERT(hs::db::TableRole(name) == hs::db::Role::Player); // the role list knows content as Player
			for (const auto role : {hs::db::Role::Runtime, hs::db::Role::Logs}) {
				const auto& list = hs::db::RoleTables(role);
				TEST_ASSERT(std::find(list.begin(), list.end(), name) == list.end());
			}
		}
	}

	void GrantSqlTest()
	{
		namespace cr = hs::db::content_reads;
		const auto sql = cr::ReaderGrantSql("'hs_content_ro'@'%'", "peq", {"zone", "npc_types", "account", "hs_content_meta"});
		TEST_ASSERT_EQUALS(sql[0], std::string("GRANT SELECT ON `peq`.`hs_content_meta` TO 'hs_content_ro'@'%';"));
		size_t grants = 0, missing = 0;
		for (const auto& line : sql) {
			TEST_ASSERT(line.find("account") == std::string::npos); // never granted, never listed
			TEST_ASSERT(line.find("INSERT") == std::string::npos && line.find("UPDATE") == std::string::npos);
			if (line.rfind("GRANT SELECT ON", 0) == 0) {
				++grants;
				TEST_ASSERT(missing == 0); // the grants come first
			}
			else {
				TEST_ASSERT(line.rfind("-- not granted (missing): ", 0) == 0);
				++missing;
			}
		}
		TEST_ASSERT_EQUALS(grants, static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(missing, cr::ReaderTables().size() - 3);
	}

	void WaitStepTest()
	{
		namespace cr = hs::db::content_reads;
		cr::Settings s;
		s.gtid_wait_ms = 1000;
		s.gtid_poll_ms = 20;
		std::vector<cr::Probe> answers;
		std::vector<std::string> asked;
		auto probe = [&](const std::string& pos) {
			asked.push_back(pos);
			auto a = answers.front();
			answers.erase(answers.begin());
			return a;
		};

		// caught up already: one probe, at once
		cr::WaitState w{100};
		answers = {cr::Probe::Reached};
		TEST_ASSERT(cr::Step(w, s, "0-1-5", 100, probe) == cr::Decision::Run);
		TEST_ASSERT_EQUALS(asked.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(asked[0], std::string("0-1-5"));

		// behind, then caught up: no probe before the poll interval
		w       = cr::WaitState{100};
		answers = {cr::Probe::NotYet, cr::Probe::Reached};
		asked.clear();
		TEST_ASSERT(cr::Step(w, s, "0-1-5", 100, probe) == cr::Decision::Wait);
		TEST_ASSERT(cr::Step(w, s, "0-1-5", 110, probe) == cr::Decision::Wait);
		TEST_ASSERT_EQUALS(asked.size(), static_cast<size_t>(1));
		TEST_ASSERT(cr::Step(w, s, "0-1-5", 120, probe) == cr::Decision::Run);
		TEST_ASSERT_EQUALS(w.polls, 2u);

		// never caught up: the primary after gtid_wait_ms
		w = cr::WaitState{100};
		answers.assign(200, cr::Probe::NotYet);
		uint64_t     now = 100;
		cr::Decision d   = cr::Decision::Wait;
		while (d == cr::Decision::Wait && now < 5000) {
			d = cr::Step(w, s, "0-1-5", now, probe);
			now += 5;
		}
		TEST_ASSERT(d == cr::Decision::RunOnPrimary);
		TEST_ASSERT(now - 5 >= 1100 && now - 5 < 1130);

		// the reader cannot answer: the primary at once
		w       = cr::WaitState{100};
		answers = {cr::Probe::Failed};
		TEST_ASSERT(cr::Step(w, s, "0-1-5", 100, probe) == cr::Decision::RunOnPrimary);
	}

	// check mode: reads go to the reader, a refused one runs on the primary and is counted by shape, writes stay
	void RouterCheckTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		r.fail = [](const std::string& sql) {
			return sql.find("account") != std::string::npos || sql.find("character_data") != std::string::npos ? 1142u : 0u;
		};
		auto router = std::make_shared<cr::Router>(cr::Mode::Check, cr::Settings{}, std::move(reader));
		primary.SetRoute(router);
		TEST_ASSERT(cr::RouterFor(primary) == router);

		TEST_ASSERT(primary.QueryDatabase("SELECT * FROM zone WHERE id = 1").Success());
		TEST_ASSERT_EQUALS(r.Count("FROM zone"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(p.Count("FROM zone"), static_cast<size_t>(0));

		TEST_ASSERT(primary.QueryDatabase("SELECT * FROM account WHERE id = 5").Success());
		TEST_ASSERT(primary.QueryDatabase("SELECT * FROM account WHERE id = 6").Success());
		TEST_ASSERT(primary.QueryDatabase("SELECT * FROM character_data WHERE id = 6").Success());
		TEST_ASSERT_EQUALS(r.Count("FROM account"), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(p.Count("FROM account"), static_cast<size_t>(2)); // run on the primary after the refusal
		const auto shapes = router->RefusedShapes();
		TEST_ASSERT_EQUALS(shapes.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(shapes.at("SELECT * FROM account WHERE id = ?"), static_cast<uint64_t>(2));

		TEST_ASSERT(primary.QueryDatabase("UPDATE npc_types SET name = 'x' WHERE id = 1").Success());
		TEST_ASSERT_EQUALS(r.Count("UPDATE"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(p.Count("UPDATE"), static_cast<size_t>(1));

		TEST_ASSERT(primary.QueryDatabase("SELECT LAST_INSERT_ID()").Success());
		TEST_ASSERT(primary.QueryDatabase("SHOW TABLES LIKE 'zone'").Success());
		TEST_ASSERT_EQUALS(r.Count("LAST_INSERT_ID"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(r.Count("SHOW"), static_cast<size_t>(0));

		const auto c = router->GetCounters();
		TEST_ASSERT_EQUALS(c.routed, static_cast<uint64_t>(1));
		TEST_ASSERT_EQUALS(c.refused, static_cast<uint64_t>(3));
		TEST_ASSERT_EQUALS(c.writes, static_cast<uint64_t>(1));
		TEST_ASSERT_EQUALS(c.failed, static_cast<uint64_t>(0));

		// another error on the reader (a table it lacks): the primary answers, counted as failed
		r.fail = [](const std::string&) { return 1146u; };
		TEST_ASSERT(primary.QueryDatabase("SELECT * FROM items").Success());
		TEST_ASSERT_EQUALS(p.Count("FROM items"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(router->GetCounters().failed, static_cast<uint64_t>(1));
	}

	// transactions, strict transactions and PrimaryScope keep reads on the primary
	void RouterPinnedTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		primary.SetRoute(std::make_shared<cr::Router>(cr::Mode::Replica, cr::Settings{}, std::move(reader)));

		primary.QueryDatabase("START TRANSACTION");
		primary.QueryDatabase("SELECT a FROM zone");
		primary.QueryDatabase("COMMIT");
		TEST_ASSERT_EQUALS(r.Count("SELECT a"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(p.Count("SELECT a"), static_cast<size_t>(1));
		primary.QueryDatabase("SELECT b FROM zone");
		TEST_ASSERT_EQUALS(r.Count("SELECT b"), static_cast<size_t>(1));

		primary.TransactionBeginStrict();
		primary.QueryDatabase("SELECT c FROM zone");
		primary.TransactionCommitStrict();
		TEST_ASSERT_EQUALS(r.Count("SELECT c"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(p.Count("SELECT c"), static_cast<size_t>(1));

		{
			cr::PrimaryScope scope;
			TEST_ASSERT(cr::PrimaryScope::Active());
			primary.QueryDatabase("SELECT d FROM zone");
		}
		TEST_ASSERT(!cr::PrimaryScope::Active());
		TEST_ASSERT_EQUALS(r.Count("SELECT d"), static_cast<size_t>(0));
		primary.QueryDatabase("SELECT e FROM zone");
		TEST_ASSERT_EQUALS(r.Count("SELECT e"), static_cast<size_t>(1));
		// nothing but the routed reads ever reached the reader
		for (const auto& s : r.sent) {
			TEST_ASSERT(s.rfind("SELECT", 0) == 0);
		}
	}

	// a reader that lost its connection is left alone for kDownMs; the primary answers meanwhile
	void RouterDownTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore   primary;
		Fake     p, r;
		uint64_t now = 1000;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		r.fail      = [](const std::string&) { return 2013u; };
		auto router = std::make_shared<cr::Router>(
			cr::Mode::Replica, cr::Settings{}, std::move(reader), [&now] { return now; }
		);
		primary.SetRoute(router);

		TEST_ASSERT(primary.QueryDatabase("SELECT x FROM zone").Success());
		TEST_ASSERT_EQUALS(p.Count("SELECT x"), static_cast<size_t>(1));
		const size_t tries = r.Count("SELECT x");
		TEST_ASSERT(tries >= 1);
		now += cr::Router::kDownMs - 1;
		TEST_ASSERT(primary.QueryDatabase("SELECT x FROM zone").Success());
		TEST_ASSERT_EQUALS(r.Count("SELECT x"), tries); // not asked while down
		TEST_ASSERT(router->ProbeGtid("0-1-1") == cr::Probe::Failed);
		TEST_ASSERT_EQUALS(r.Count("MASTER_GTID_WAIT"), static_cast<size_t>(0));
		now += 2;
		r.fail = [](const std::string&) { return 0u; };
		TEST_ASSERT(primary.QueryDatabase("SELECT x FROM zone").Success());
		TEST_ASSERT_EQUALS(r.Count("SELECT x"), tries + 1);
		TEST_ASSERT_EQUALS(p.Count("SELECT x"), static_cast<size_t>(2));

		// the probe's statement; a position that does not parse is never sent
		router->ProbeGtid("0-1-7,1-2-3");
		TEST_ASSERT_EQUALS(r.Count("SELECT MASTER_GTID_WAIT('0-1-7,1-2-3', 0)"), static_cast<size_t>(1));
		TEST_ASSERT(router->ProbeGtid("0-1-7'; DROP TABLE x; --") == cr::Probe::Failed);
		TEST_ASSERT_EQUALS(r.Count("DROP"), static_cast<size_t>(0));
	}

	void RouterOffTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		primary.SetRoute(std::make_shared<cr::Router>(cr::Mode::Off, cr::Settings{}, std::move(reader)));
		primary.QueryDatabase("SELECT x FROM zone");
		TEST_ASSERT(r.sent.empty());
		TEST_ASSERT_EQUALS(p.sent.size(), static_cast<size_t>(1));

		DBcore plain;
		TEST_ASSERT(!cr::RouterFor(plain));
	}

	// the zone's gate: runs at once without a replica; with one, probes the position (from the message, else the
	// primary's) on the reader
	void GateTest()
	{
		namespace cr = hs::db::content_reads;
		{
			DBcore         plain;
			cr::RereadGate gate;
			TEST_ASSERT(gate.Check(plain, "0-1-5", false, 10) == cr::Decision::Run);
		}
		{
			DBcore primary;
			Fake   p, r;
			p.Hook(primary);
			auto reader = std::make_unique<DBcore>();
			r.Hook(*reader);
			primary.SetRoute(std::make_shared<cr::Router>(cr::Mode::Check, cr::Settings{}, std::move(reader)));
			cr::RereadGate gate;
			TEST_ASSERT(gate.Check(primary, "0-1-5", false, 10) == cr::Decision::Run); // check mode: same server, no wait
			TEST_ASSERT(r.sent.empty() && p.sent.empty());
		}
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		auto router = std::make_shared<cr::Router>(cr::Mode::Replica, cr::Settings{}, std::move(reader));
		primary.SetRoute(router);
		cr::RereadGate gate;
		// the test hooks give no rows, so the probe fails and the re-read uses the primary
		TEST_ASSERT(gate.Check(primary, "0-1-5", false, 10) == cr::Decision::RunOnPrimary);
		TEST_ASSERT_EQUALS(r.Count("MASTER_GTID_WAIT('0-1-5', 0)"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(p.Count("gtid_binlog_pos"), static_cast<size_t>(0));
		gate.Done(primary, cr::Decision::RunOnPrimary, 118, 20);
		TEST_ASSERT_EQUALS(p.Count("FROM hs_content_meta"), static_cast<size_t>(1)); // asked on the primary
		TEST_ASSERT_EQUALS(r.Count("FROM hs_content_meta"), static_cast<size_t>(0));
		// the timed-out wait left a hold (GateHoldTest); the replica catches up
		TEST_ASSERT(router->Holding());
		router->Reached("0-1-5", 25);
		TEST_ASSERT(!router->Holding());
		// no position in the message: the primary's is read (none here: no binary log), nothing to wait for
		TEST_ASSERT(gate.Check(primary, "", false, 30) == cr::Decision::Run);
		TEST_ASSERT_EQUALS(p.Count("SELECT @@global.gtid_binlog_pos"), static_cast<size_t>(1));
		gate.Done(primary, cr::Decision::Run, 0, 30);
		// a position, but a merged message lacked one: the primary's is read too, then the probe
		TEST_ASSERT(gate.Check(primary, "0-1-6", true, 40) == cr::Decision::RunOnPrimary);
		TEST_ASSERT_EQUALS(p.Count("SELECT @@global.gtid_binlog_pos"), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(r.Count("MASTER_GTID_WAIT('0-1-6', 0)"), static_cast<size_t>(1));
	}

	void InvalidateGtidTest()
	{
		namespace inv = hs::content::invalidate;
		inv::Invalidate in;
		in.version     = 118;
		in.reload_mask = 1ull << *inv::ReloadTypeByName("Loot");
		in.npc_types   = {7, 9};
		std::string v1, v2, error;
		TEST_ASSERT(inv::Encode(in, v1));
		TEST_ASSERT_EQUALS(v1.size(), inv::kHeaderSize + 8);
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(v1[4])), 1); // no position: format 1, as before

		in.gtid = "0-1-4711";
		TEST_ASSERT(inv::Encode(in, v2));
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(v2[4])), 2);
		TEST_ASSERT_EQUALS(v2.size(), v1.size() + 2 + 8);
		TEST_ASSERT_EQUALS(v2.substr(0, 4), v1.substr(0, 4));
		TEST_ASSERT_EQUALS(v2.substr(6, v1.size() - 6), v1.substr(6)); // the same fields, then the position
		inv::Invalidate out;
		TEST_ASSERT(inv::Decode(v2.data(), v2.size(), out, error));
		TEST_ASSERT_EQUALS(out.gtid, std::string("0-1-4711"));
		TEST_ASSERT_EQUALS(out.version, 118u);
		TEST_ASSERT(out.npc_types == in.npc_types);
		TEST_ASSERT(inv::Describe(out).find("gtid 0-1-4711") != std::string::npos);

		// a later format's extra bytes are skipped
		auto later = v2 + std::string("\x01\x02\x03", 3);
		later[4]   = 3;
		TEST_ASSERT(inv::Decode(later.data(), later.size(), out, error));
		TEST_ASSERT_EQUALS(out.gtid, std::string("0-1-4711"));
		// cut short: refused
		TEST_ASSERT(!inv::Decode(v2.data(), v2.size() - 1, out, error));
		TEST_ASSERT(error.find("format 2") != std::string::npos);
		TEST_ASSERT(!inv::Decode(v2.data(), v1.size() + 1, out, error));
		// a position that does not parse is dropped, the rest is kept
		auto junk = v2;
		junk.replace(junk.size() - 8, 8, "0-1-47x1");
		TEST_ASSERT(inv::Decode(junk.data(), junk.size(), out, error));
		TEST_ASSERT(out.gtid.empty());
		TEST_ASSERT_EQUALS(out.version, 118u);
		// the encoder refuses one
		in.gtid = "nope";
		TEST_ASSERT(!inv::Encode(in, v2, &error));

		// merged packets: positions merged, a packet without one changes nothing
		inv::Invalidate a, b, c;
		a.gtid = "0-1-5";
		b.gtid = "0-1-9,1-1-2";
		a.Merge(b);
		TEST_ASSERT(!a.gtid_incomplete);
		a.Merge(c);
		TEST_ASSERT_EQUALS(a.gtid, std::string("0-1-9,1-1-2"));
		TEST_ASSERT(a.gtid_incomplete); // c carried none: the zone reads the primary's position too
		TEST_ASSERT(c.Empty());
		c.gtid = "0-1-1";
		TEST_ASSERT(c.Empty()); // a position alone is no work
	}

	void PublishedGtidTest()
	{
		namespace proto = hs::control::protocol;
		proto::Published p;
		std::string      error;
		TEST_ASSERT(proto::ParsePublished(nlohmann::json::parse(R"({"version": 5, "gtid": "1-2-3, 0-1-9"})"), p, error));
		TEST_ASSERT_EQUALS(p.gtid, std::string("0-1-9,1-2-3"));
		TEST_ASSERT_EQUALS(proto::PublishedJson(p)["gtid"].get<std::string>(), std::string("0-1-9,1-2-3"));
		TEST_ASSERT(!proto::ParsePublished(nlohmann::json::parse(R"({"gtid": "0-1"})"), p, error));
		TEST_ASSERT(error.find("gtid") != std::string::npos);
		TEST_ASSERT(!proto::ParsePublished(nlohmann::json::parse(R"({"gtid": 5})"), p, error));
		TEST_ASSERT(proto::ParsePublished(nlohmann::json::parse(R"({"gtid": null})"), p, error));
		TEST_ASSERT(p.gtid.empty());
		TEST_ASSERT(!proto::PublishedJson(p).contains("gtid")); // left out when none, as older builds send it

		proto::Published a, b;
		a.gtid = "0-1-5";
		b.gtid = "0-1-8";
		TEST_ASSERT(proto::MergePublished(a, b));
		TEST_ASSERT_EQUALS(a.gtid, std::string("0-1-8"));
		proto::Published round;
		TEST_ASSERT(proto::ParsePublished(proto::PublishedJson(a), round, error));
		TEST_ASSERT_EQUALS(round.gtid, a.gtid);
	}

	// a unit pins reads only once it has begun (holds a transaction): the catch-all's reads before its first write
	// are routed like any other
	void RouterUnitTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		primary.SetRoute(std::make_shared<cr::Router>(cr::Mode::Replica, cr::Settings{}, std::move(reader)));
		{
			hs::db::UnitScope u(primary, "test", 7);
			primary.QueryDatabase("SELECT a FROM zone");
			TEST_ASSERT_EQUALS(r.Count("SELECT a"), static_cast<size_t>(1)); // not begun: routed
			primary.QueryDatabase("UPDATE npc_types SET hp = 1 WHERE id = 1");
			TEST_ASSERT(primary.Unit().begun);
			primary.QueryDatabase("SELECT b FROM zone");
			TEST_ASSERT_EQUALS(r.Count("SELECT b"), static_cast<size_t>(0)); // begun: pinned
			TEST_ASSERT_EQUALS(p.Count("SELECT b"), static_cast<size_t>(1));
		}
		primary.QueryDatabase("SELECT c FROM zone");
		TEST_ASSERT_EQUALS(r.Count("SELECT c"), static_cast<size_t>(1));
	}

	// check mode: a read that must stay on the primary is checked with EXPLAIN on the reader, so a refused table in a
	// transaction or a begun unit is still listed; reads never get the reader's answer there
	void RouterDryRunTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		r.fail      = [](const std::string& sql) { return sql.find("account") != std::string::npos ? 1142u : 0u; };
		auto router = std::make_shared<cr::Router>(cr::Mode::Check, cr::Settings{}, std::move(reader));
		primary.SetRoute(router);
		primary.QueryDatabase("START TRANSACTION");
		primary.QueryDatabase("SELECT * FROM account WHERE id = 1");
		primary.QueryDatabase("SELECT * FROM zone WHERE id = 1");
		primary.QueryDatabase("SELECT @@global.gtid_binlog_pos");
		primary.QueryDatabase("COMMIT");
		TEST_ASSERT_EQUALS(r.Count("EXPLAIN SELECT * FROM account"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(r.Count("EXPLAIN SELECT * FROM zone"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(r.Count("gtid_binlog_pos"), static_cast<size_t>(0)); // not eligible: not checked
		TEST_ASSERT_EQUALS(p.Count("SELECT * FROM account"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(p.Count("SELECT * FROM zone"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(router->GetCounters().refused, static_cast<uint64_t>(1));
		TEST_ASSERT_EQUALS(router->RefusedShapes().count("SELECT * FROM account WHERE id = ?"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(router->GetCounters().routed, static_cast<uint64_t>(0));

		// replica mode never dry-runs
		DBcore primary2;
		Fake   p2, r2;
		p2.Hook(primary2);
		auto reader2 = std::make_unique<DBcore>();
		r2.Hook(*reader2);
		primary2.SetRoute(std::make_shared<cr::Router>(cr::Mode::Replica, cr::Settings{}, std::move(reader2)));
		primary2.QueryDatabase("START TRANSACTION");
		primary2.QueryDatabase("SELECT * FROM zone");
		primary2.QueryDatabase("COMMIT");
		TEST_ASSERT(r2.sent.empty());
	}

	// the hold: every read on the primary until the reader reaches the held position, polled from the tick
	void RouterHoldTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore      primary;
		Fake        p, r;
		uint64_t    now = 100;
		cr::Probe   answer = cr::Probe::NotYet;
		std::vector<std::string> probed;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		auto router = std::make_shared<cr::Router>(cr::Mode::Replica, cr::Settings{}, std::move(reader), [&now] { return now; });
		router->SetProbeForTest([&](const std::string& pos) {
			probed.push_back(pos);
			return answer;
		});
		primary.SetRoute(router);

		router->HoldPrimaryUntil("", now, "test");     // nothing to wait for
		router->HoldPrimaryUntil("junk", now, "test"); // not a position
		TEST_ASSERT(!router->Holding());
		router->HoldPrimaryUntil("0-1-5", now, "test");
		TEST_ASSERT(router->Holding());
		primary.QueryDatabase("SELECT a FROM zone");
		TEST_ASSERT_EQUALS(r.Count("SELECT a"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(p.Count("SELECT a"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(router->GetCounters().held, static_cast<uint64_t>(1));

		cr::Tick(primary, now); // polls at once: not yet
		TEST_ASSERT_EQUALS(probed.size(), static_cast<size_t>(1));
		TEST_ASSERT(router->Holding());
		now += 5;
		cr::Tick(primary, now); // before gtid_poll_ms: no poll
		TEST_ASSERT_EQUALS(probed.size(), static_cast<size_t>(1));
		router->HoldPrimaryUntil("0-1-9,1-1-2", now, "test"); // merged
		TEST_ASSERT_EQUALS(router->HeldPosition(), std::string("0-1-9,1-1-2"));
		answer = cr::Probe::Failed;
		cr::Tick(primary, now); // a new position polls at once; the reader down: stays held, polled each second
		TEST_ASSERT_EQUALS(probed.back(), std::string("0-1-9,1-1-2"));
		TEST_ASSERT(router->Holding());
		now += 100;
		cr::Tick(primary, now);
		TEST_ASSERT_EQUALS(probed.size(), static_cast<size_t>(2));
		answer = cr::Probe::Reached;
		now += cr::Router::kHoldDownPollMs;
		cr::Tick(primary, now);
		TEST_ASSERT(!router->Holding());
		TEST_ASSERT(router->HeldPosition().empty());
		primary.QueryDatabase("SELECT b FROM zone");
		TEST_ASSERT_EQUALS(r.Count("SELECT b"), static_cast<size_t>(1));

		// check mode holds nothing
		DBcore primary2;
		auto   check = std::make_shared<cr::Router>(cr::Mode::Check, cr::Settings{}, std::make_unique<DBcore>());
		check->HoldPrimaryUntil("0-1-5", now, "test");
		TEST_ASSERT(!check->Holding());
	}

	// a re-read that timed out holds content_db on the primary, so what it leaves to load later (an NPC type at its
	// next spawn) is not read from the lagging replica; the hold ends once the replica has the position
	void GateHoldTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore    primary;
		Fake      p, r;
		cr::Probe answer = cr::Probe::NotYet;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		cr::Settings settings;
		settings.gtid_wait_ms = 100;
		settings.gtid_poll_ms = 10;
		auto router = std::make_shared<cr::Router>(cr::Mode::Replica, settings, std::move(reader));
		router->SetProbeForTest([&](const std::string&) { return answer; });
		primary.SetRoute(router);
		cr::RereadGate gate;
		TEST_ASSERT(gate.Check(primary, "0-1-5", false, 1000) == cr::Decision::Wait);
		TEST_ASSERT(!router->Holding());
		TEST_ASSERT(gate.Check(primary, "0-1-5", false, 1050) == cr::Decision::Wait);
		TEST_ASSERT(gate.Check(primary, "0-1-5", false, 1100) == cr::Decision::RunOnPrimary);
		TEST_ASSERT(router->Holding());
		TEST_ASSERT_EQUALS(router->HeldPosition(), std::string("0-1-5"));
		// a spawn after the re-read: still the primary
		primary.QueryDatabase("SELECT * FROM npc_types WHERE id = 1234");
		TEST_ASSERT_EQUALS(r.Count("npc_types"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(p.Count("npc_types"), static_cast<size_t>(1));
		answer = cr::Probe::Reached;
		cr::Tick(primary, 1200);
		TEST_ASSERT(!router->Holding());
		primary.QueryDatabase("SELECT * FROM npc_types WHERE id = 1234");
		TEST_ASSERT_EQUALS(r.Count("npc_types"), static_cast<size_t>(1));

		// a wait that reaches the position holds nothing
		TEST_ASSERT(gate.Check(primary, "0-1-6", false, 2000) == cr::Decision::Run);
		TEST_ASSERT(!router->Holding());

		// a feed notice's hold (a later position) is waited for with the publish's, and ends when the wait does
		std::vector<std::string> probed;
		router->SetProbeForTest([&](const std::string& pos) {
			probed.push_back(pos);
			return cr::Probe::Reached;
		});
		router->HoldPrimaryUntil("0-1-9", 3000, "test");
		TEST_ASSERT(gate.Check(primary, "0-1-7", false, 3000) == cr::Decision::Run);
		TEST_ASSERT_EQUALS(probed.back(), std::string("0-1-9"));
		TEST_ASSERT(!router->Holding());
		// Reached for a position that does not cover the hold leaves it
		router->HoldPrimaryUntil("0-1-9,1-1-1", 3100, "test");
		router->Reached("0-1-9", 3100);
		TEST_ASSERT(router->Holding());
		router->Reached("0-1-10,1-1-1", 3100);
		TEST_ASSERT(!router->Holding());
	}

	// each arrival of messages without a position reads the primary's position again during one wait
	void GateIncompleteTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r;
		p.Hook(primary);
		auto reader = std::make_unique<DBcore>();
		r.Hook(*reader);
		auto router = std::make_shared<cr::Router>(cr::Mode::Replica, cr::Settings{}, std::move(reader));
		router->SetProbeForTest([](const std::string&) { return cr::Probe::NotYet; });
		primary.SetRoute(router);
		cr::RereadGate gate;
		TEST_ASSERT(gate.Check(primary, "0-1-5", true, 10) == cr::Decision::Wait);
		TEST_ASSERT_EQUALS(p.Count("SELECT @@global.gtid_binlog_pos"), static_cast<size_t>(1));
		TEST_ASSERT(gate.Check(primary, "0-1-5", false, 40) == cr::Decision::Wait);
		TEST_ASSERT_EQUALS(p.Count("SELECT @@global.gtid_binlog_pos"), static_cast<size_t>(1));
		TEST_ASSERT(gate.Check(primary, "0-1-5", true, 70) == cr::Decision::Wait); // a hand publish arrived
		TEST_ASSERT_EQUALS(p.Count("SELECT @@global.gtid_binlog_pos"), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(r.Count("gtid_binlog_pos"), static_cast<size_t>(0)); // always the primary's
	}

	// a content feed notice reads the primary's position (replica mode only)
	void FeedNoticeTest()
	{
		namespace cr = hs::db::content_reads;
		for (auto mode : {cr::Mode::Check, cr::Mode::Replica}) {
			DBcore primary;
			Fake   p, r;
			p.Hook(primary);
			auto reader = std::make_unique<DBcore>();
			r.Hook(*reader);
			primary.SetRoute(std::make_shared<cr::Router>(mode, cr::Settings{}, std::move(reader)));
			cr::HoldForFeedNotice(primary, 10);
			TEST_ASSERT_EQUALS(
				p.Count("SELECT @@global.gtid_binlog_pos"), static_cast<size_t>(mode == cr::Mode::Replica ? 1 : 0)
			);
			TEST_ASSERT(r.sent.empty());
		}
		DBcore plain;
		cr::HoldForFeedNotice(plain, 10); // no router: nothing
		cr::Tick(plain, 10);
	}

	// a lost reader: no retry on the zone's thread, the primary answers at once, and the reconnect thread opens a new
	// reader that the next read uses
	void RouterReconnectTest()
	{
		namespace cr = hs::db::content_reads;
		DBcore primary;
		Fake   p, r1, r2;
		p.Hook(primary);
		auto first = std::make_unique<DBcore>();
		r1.Hook(*first);
		r1.fail = [](const std::string&) { return 2013u; };
		std::atomic<int> opened{0};
		auto router = std::make_shared<cr::Router>(
			cr::Mode::Replica, cr::Settings{}, std::move(first), cr::Router::Clock{},
			[&]() -> std::unique_ptr<DBcore> {
				auto fresh = std::make_unique<DBcore>();
				r2.Hook(*fresh);
				++opened;
				return fresh;
			}
		);
		primary.SetRoute(router);
		TEST_ASSERT(router->ReaderUp());
		TEST_ASSERT(primary.QueryDatabase("SELECT x FROM zone").Success());
		TEST_ASSERT_EQUALS(r1.Count("SELECT x"), static_cast<size_t>(1)); // sent once: no retry
		TEST_ASSERT_EQUALS(p.Count("SELECT x"), static_cast<size_t>(1));
		for (int i = 0; i < 200 && !router->ReaderUp(); ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		TEST_ASSERT(router->ReaderUp());
		TEST_ASSERT_EQUALS(opened.load(), 1);
		TEST_ASSERT(primary.QueryDatabase("SELECT y FROM zone").Success());
		TEST_ASSERT_EQUALS(r2.Count("SELECT y"), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(r1.Count("SELECT y"), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(p.Count("SELECT y"), static_cast<size_t>(0));

		// the reader connection's settings: short timeouts, no retry
		const auto o = cr::Router::ReaderOptions();
		TEST_ASSERT(!o.retry_once);
		TEST_ASSERT(o.connect_timeout_s > 0 && o.connect_timeout_s <= 2);
		TEST_ASSERT(o.read_timeout_s > 0 && o.read_timeout_s <= 2);
		TEST_ASSERT(o.init_command.find("max_statement_time") != std::string::npos);
	}

	// format 2 goes only to links that speak the servertalk version that reads it
	void ServertalkGtidTest()
	{
		namespace inv = hs::content::invalidate;
		TEST_ASSERT(SERVERTALK_VERSION >= inv::kGtidServertalk);
		TEST_ASSERT(SERVERTALK_MIN_PEER < inv::kGtidServertalk); // older zones are still talked to (format 1)
	}

	// delivery puts the position on every pending set before the merge, so each merged request carries it and was
	// measured with it
	void MergePendingGtidTest()
	{
		namespace cc = hs::content::changes;
		std::vector<cc::Pending> pending(3);
		for (size_t i = 0; i < pending.size(); ++i) {
			pending[i].id           = i + 1;
			pending[i].version      = static_cast<uint32_t>(10 + i);
			pending[i].effects.gtid = "0-1-77";
		}
		const auto requests = cc::MergePending(pending);
		TEST_ASSERT_EQUALS(requests.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(requests[0].gtid, std::string("0-1-77"));
		TEST_ASSERT(hs::control::protocol::PublishedFits(requests[0]));
	}
};
