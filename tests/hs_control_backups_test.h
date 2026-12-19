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

// Backups (slices D5-10 and D5-11; docs/server/hot-patch-ops.md 12.3.1 and 12.5.1): GET backups' summary and alerts
// from hs_backup_runs rows (stream running, stale, down, gaps; dumps, LAN copies and restore tests good, old, failed;
// requests nobody claimed), the run JSON, the kinds POST backups/run takes, the routes and their permissions, custom
// migration 27, the restore test's SQL audit chain check against the C++ canonical JSON (its field order), and
// (BackupScriptsTest) the backup container's own shell tests, utils/backup/tests/run_tests.sh.

#include "hs-control/api/api.h"
#include "hs-control/backups.h"

#include "common/database/database_update.h"
#include "common/hs_audit.h"
#include "common/version.h"

#include "cppunit/cpptest.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <uv.h>
#else
#include <sys/wait.h>
#endif
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class HsControlBackupsTest : public Test::Suite {
public:
	HsControlBackupsTest()
	{
		TEST_ADD(HsControlBackupsTest::KindsTest);
		TEST_ADD(HsControlBackupsTest::RunJsonTest);
		TEST_ADD(HsControlBackupsTest::NothingYetTest);
		TEST_ADD(HsControlBackupsTest::HealthyTest);
		TEST_ADD(HsControlBackupsTest::StreamTest);
		TEST_ADD(HsControlBackupsTest::GapTest);
		TEST_ADD(HsControlBackupsTest::DumpTest);
		TEST_ADD(HsControlBackupsTest::ArchiveTest);
		TEST_ADD(HsControlBackupsTest::PendingTest);
		TEST_ADD(HsControlBackupsTest::RestoreTest);
		TEST_ADD(HsControlBackupsTest::AuditSqlFieldsTest);
		TEST_ADD(HsControlBackupsTest::RoutesTest);
		TEST_ADD(HsControlBackupsTest::MigrationTest);
	}

private:
	using Run  = hs::control::backups::Run;
	using json = nlohmann::json;

	static constexpr int64_t kNow = 1'800'000'000;

	static Run Make(uint64_t id, const char* kind, const char* state, std::optional<bool> ok, int64_t ago, json detail = nullptr)
	{
		Run r;
		r.id           = id;
		r.kind         = kind;
		r.state        = state;
		r.requested_by = "system";
		r.requested_at = kNow - ago;
		r.started_at   = std::string(state) == "requested" ? 0 : kNow - ago;
		r.ended_at     = std::string(state) == "done" ? kNow - ago : 0;
		r.updated_at   = std::string(state) == "requested" ? 0 : kNow - ago;
		r.ok           = ok;
		r.detail       = std::move(detail);
		return r;
	}

	static std::vector<std::string> Codes(const json& summary)
	{
		std::vector<std::string> out;
		for (const auto& a : summary["alerts"]) {
			out.push_back(a["code"].get<std::string>());
		}
		return out;
	}

	static bool Has(const json& summary, const std::string& code)
	{
		for (const auto& c : Codes(summary)) {
			if (c == code) {
				return true;
			}
		}
		return false;
	}

	// A healthy set: a stream running with a fresh heartbeat, a good dump 3 h old, a good LAN copy 2 min old, a good
	// restore test 2 days old.
	static std::vector<Run> Healthy()
	{
		return {
			Make(1, "stream", "running", std::nullopt, 30, json{{"file", "main-bin.000007"}, {"lag_bytes", 0}}),
			Make(2, "dump", "done", true, 3 * 3600, json{{"name", "2026-12-14T040000Z"}, {"gtid", "1-1-99"}}),
			Make(3, "archive", "done", true, 120, json{{"method", "restic"}, {"count", 12}}),
			Make(4, "restore_test", "done", true, 2 * 86400, json{{"ok", true}, {"from", "disk"}}),
		};
	}

	void KindsTest()
	{
		using namespace hs::control::backups;
		TEST_ASSERT(RunnableKind("dump"));
		TEST_ASSERT(RunnableKind("archive"));
		TEST_ASSERT(!RunnableKind("stream")); // the container runs it always
		TEST_ASSERT(RunnableKind("restore_test")); // D5-11
		TEST_ASSERT(!RunnableKind(""));
		TEST_ASSERT(!RunnableKind("dump'"));
		TEST_ASSERT(KnownKind("stream") && KnownKind("restore_test") && KnownKind("dump") && KnownKind("archive"));
		TEST_ASSERT(!KnownKind("x"));
		TEST_ASSERT(RestoreSource("disk") && RestoreSource("lan"));
		TEST_ASSERT(!RestoreSource("") && !RestoreSource("s3") && !RestoreSource("cloud"));
	}

	void RunJsonTest()
	{
		auto r = Make(7, "dump", "requested", std::nullopt, 10, json{{"source", "web"}});
		auto j = hs::control::backups::RunJson(r);
		TEST_ASSERT_EQUALS(j["id"].get<uint64_t>(), 7u);
		TEST_ASSERT(j["ok"].is_null());
		TEST_ASSERT(j["started_at"].is_null());
		TEST_ASSERT(j["ended_at"].is_null());
		TEST_ASSERT_EQUALS(j["requested_at"].get<int64_t>(), kNow - 10);
		TEST_ASSERT_EQUALS(j["detail"]["source"].get<std::string>(), std::string("web"));
		r = Make(8, "dump", "done", false, 5);
		j = hs::control::backups::RunJson(r);
		TEST_ASSERT(j["ok"].is_boolean() && !j["ok"].get<bool>());
	}

	void NothingYetTest()
	{
		auto s = hs::control::backups::Summary({}, kNow);
		TEST_ASSERT_EQUALS(s["stream"]["state"].get<std::string>(), std::string("never"));
		TEST_ASSERT(Has(s, "stream_down"));
		TEST_ASSERT(Has(s, "no_dump"));
		TEST_ASSERT(Has(s, "no_lan_copy"));
		TEST_ASSERT(Has(s, "no_restore_test"));
		TEST_ASSERT(s["last_dump"].is_null() && s["last_good_archive"].is_null());
		TEST_ASSERT(s["last_restore_test"].is_null() && s["last_good_restore_test"].is_null());
		TEST_ASSERT(s["pending"].empty());
	}

	void HealthyTest()
	{
		auto s = hs::control::backups::Summary(Healthy(), kNow);
		TEST_ASSERT_EQUALS(s["alerts"].size(), 0u);
		TEST_ASSERT_EQUALS(s["stream"]["state"].get<std::string>(), std::string("running"));
		TEST_ASSERT_EQUALS(s["stream"]["file"].get<std::string>(), std::string("main-bin.000007"));
		TEST_ASSERT_EQUALS(s["stream"]["heartbeat_age_s"].get<int64_t>(), 30);
		TEST_ASSERT_EQUALS(s["last_good_dump"]["id"].get<uint64_t>(), 2u);
		TEST_ASSERT_EQUALS(s["last_good_archive"]["detail"]["count"].get<int>(), 12);
		TEST_ASSERT_EQUALS(s["last_good_restore_test"]["id"].get<uint64_t>(), 4u);
		// the stream's running row is pending (state running)
		TEST_ASSERT_EQUALS(s["pending"].size(), 1u);
	}

	void StreamTest()
	{
		using hs::control::backups::Summary;
		// heartbeat 4 minutes old: the container stopped without closing its row
		auto rows = Healthy();
		rows[0]   = Make(1, "stream", "running", std::nullopt, 240, json{{"file", "main-bin.000007"}, {"lag_bytes", 0}});
		auto s    = Summary(rows, kNow);
		TEST_ASSERT_EQUALS(s["stream"]["state"].get<std::string>(), std::string("stale"));
		TEST_ASSERT(Has(s, "stream_stale"));
		// lag past 64 MB
		rows[0] = Make(1, "stream", "running", std::nullopt, 10, json{{"file", "x"}, {"lag_bytes", 100ll << 20}});
		s       = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "stream_lag"));
		TEST_ASSERT(!Has(s, "stream_stale"));
		// lag unknown (-1: the local newest is not on the server)
		rows[0] = Make(1, "stream", "running", std::nullopt, 10, json{{"file", "x"}, {"lag_bytes", -1}});
		TEST_ASSERT(Has(Summary(rows, kNow), "stream_lag"));
		// the stream ended and has not restarted: down, with its error
		rows[0] = Make(1, "stream", "done", false, 10, json{{"error", "cannot start: binary log off"}});
		s       = Summary(rows, kNow);
		TEST_ASSERT_EQUALS(s["stream"]["state"].get<std::string>(), std::string("down"));
		TEST_ASSERT(Has(s, "stream_down"));
		TEST_ASSERT(s["alerts"][0]["message"].get<std::string>().find("binary log off") != std::string::npos);
		// a newer failure record does not hide a running stream (gap records come after the run's row)
		rows    = Healthy();
		rows.push_back(Make(9, "stream", "done", false, 20, json{{"error", "cannot start: x"}}));
		s = Summary(rows, kNow);
		TEST_ASSERT_EQUALS(s["stream"]["state"].get<std::string>(), std::string("running"));
		TEST_ASSERT(!Has(s, "stream_down"));
	}

	void GapTest()
	{
		using hs::control::backups::Summary;
		auto rows = Healthy();
		rows.push_back(Make(10, "stream", "done", false, 3600, json{{"error", "gap before main-bin.000009"}}));
		auto s = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "stream_gap"));
		rows.back() = Make(10, "stream", "done", false, 3600, json{{"error", "reset before main-bin.000001"}});
		TEST_ASSERT(Has(Summary(rows, kNow), "stream_gap"));
		// older than the window: no longer an alert
		rows.back() = Make(10, "stream", "done", false, 8 * 86400, json{{"error", "gap before main-bin.000009"}});
		TEST_ASSERT(!Has(Summary(rows, kNow), "stream_gap"));
		// a plain stop is not a gap
		rows.back() = Make(10, "stream", "done", false, 60, json{{"error", "stopped"}});
		TEST_ASSERT(!Has(Summary(rows, kNow), "stream_gap"));
	}

	void DumpTest()
	{
		using hs::control::backups::Summary;
		auto rows = Healthy();
		rows[1]   = Make(2, "dump", "done", true, 27 * 3600);
		TEST_ASSERT(Has(Summary(rows, kNow), "dump_old"));
		// the newest dump failed, an older good one is recent: failed but not old
		rows[1] = Make(2, "dump", "done", true, 5 * 3600);
		rows.push_back(Make(4, "dump", "done", false, 60, json{{"error", "only 10 MB free"}}));
		auto s = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "dump_failed"));
		TEST_ASSERT(!Has(s, "dump_old"));
		TEST_ASSERT_EQUALS(s["last_dump"]["id"].get<uint64_t>(), 4u);
		TEST_ASSERT_EQUALS(s["last_good_dump"]["id"].get<uint64_t>(), 2u);
		// a running dump is not a failure
		rows.back() = Make(4, "dump", "running", std::nullopt, 60);
		s           = Summary(rows, kNow);
		TEST_ASSERT(!Has(s, "dump_failed"));
		// only failures: no good dump
		rows = {Make(1, "dump", "done", false, 60, json{{"error", "x"}})};
		s    = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "no_dump") && Has(s, "dump_failed"));
	}

	void ArchiveTest()
	{
		using hs::control::backups::Summary;
		auto rows = Healthy();
		rows[2]   = Make(3, "archive", "done", true, 20 * 60);
		TEST_ASSERT(Has(Summary(rows, kNow), "archive_old"));
		rows[2] = Make(3, "archive", "done", true, 60);
		rows.push_back(Make(5, "archive", "done", false, 30, json{{"error", "ssh: connect to host nas: No route"}}));
		auto s = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "archive_failed"));
		TEST_ASSERT(!Has(s, "archive_old"));
		rows = {Make(5, "archive", "done", false, 30, json{{"error", "x"}})};
		s    = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "archive_failed") && Has(s, "archive_old") && !Has(s, "no_lan_copy"));
	}

	void PendingTest()
	{
		using hs::control::backups::Summary;
		auto rows = Healthy();
		rows.push_back(Make(20, "dump", "requested", std::nullopt, 30));
		auto s = Summary(rows, kNow);
		TEST_ASSERT_EQUALS(s["pending"].size(), 2u);
		TEST_ASSERT_EQUALS(s["pending"][1]["id"].get<uint64_t>(), 20u);
		TEST_ASSERT(!Has(s, "request_waiting"));
		rows.back() = Make(20, "dump", "requested", std::nullopt, 300);
		TEST_ASSERT(Has(Summary(rows, kNow), "request_waiting"));
	}

	void RestoreTest()
	{
		using hs::control::backups::Summary;
		// the last good restore test 9 days old: the weekly run missed a week
		auto rows = Healthy();
		rows[3]   = Make(4, "restore_test", "done", true, 9 * 86400);
		auto s    = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "restore_old"));
		TEST_ASSERT(!Has(s, "restore_failed"));
		// 7 days and 23 hours: still fine (8 days is the limit)
		rows[3] = Make(4, "restore_test", "done", true, 8 * 86400 - 3600);
		TEST_ASSERT(!Has(Summary(rows, kNow), "restore_old"));
		// the newest failed, an older good one is recent: failed, not old; the error is in the message
		rows[3] = Make(4, "restore_test", "done", true, 3 * 86400);
		rows.push_back(Make(9, "restore_test", "done", false, 3600, json{{"error", "checksums: peq.account: restored 1, dump 2"}}));
		s = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "restore_failed"));
		TEST_ASSERT(!Has(s, "restore_old"));
		TEST_ASSERT_EQUALS(s["last_restore_test"]["id"].get<uint64_t>(), 9u);
		TEST_ASSERT_EQUALS(s["last_good_restore_test"]["id"].get<uint64_t>(), 4u);
		bool says = false;
		for (const auto& a : s["alerts"]) {
			says = says || a["message"].get<std::string>().find("restored 1, dump 2") != std::string::npos;
		}
		TEST_ASSERT(says);
		// one running: not a failure, and pending
		rows.back() = Make(9, "restore_test", "running", std::nullopt, 600);
		s           = Summary(rows, kNow);
		TEST_ASSERT(!Has(s, "restore_failed"));
		TEST_ASSERT_EQUALS(s["pending"].size(), 2u);
		// only failures: none has passed yet (a warning) and the failure (an error)
		rows = {Make(9, "restore_test", "done", false, 60, json{{"error", "x"}})};
		s    = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "no_restore_test") && Has(s, "restore_failed"));
		// inconclusive (cross-schema DDL in the window): a warning, not restore_failed
		rows = {Make(4, "restore_test", "done", true, 3 * 86400),
		        Make(9, "restore_test", "done", false, 60, json{{"error", "replay_target: inconclusive: ..."}, {"inconclusive", true}})};
		s    = Summary(rows, kNow);
		TEST_ASSERT(Has(s, "restore_inconclusive"));
		TEST_ASSERT(!Has(s, "restore_failed") && !Has(s, "restore_old"));
	}

	// The restore test checks the audit chain in SQL (utils/backup/lib.sh hsb_audit_verify_sql): its canonical JSON must
	// name the same fields in the same order as hs::audit::CanonicalJson, or a good chain would fail to verify.
	void AuditSqlFieldsTest()
	{
		hs::audit::Row row;
		row.id                    = 1;
		const std::string canon   = hs::audit::CanonicalJson(row);
		std::vector<std::string> cpp;
		const std::regex         key("\"([a-z_]+)\":");
		for (auto it = std::sregex_iterator(canon.begin(), canon.end(), key); it != std::sregex_iterator(); ++it) {
			cpp.push_back((*it)[1].str());
		}
		std::ifstream     f(std::string(HS_SOURCE_DIR) + "/utils/backup/lib.sh");
		std::stringstream ss;
		ss << f.rdbuf();
		const std::string lib   = ss.str();
		const auto        begin = lib.find("hsb_audit_verify_sql() {");
		const auto        end   = lib.find("CALL verify_audit();", begin);
		TEST_ASSERT(begin != std::string::npos && end != std::string::npos);
		if (begin == std::string::npos || end == std::string::npos) {
			return;
		}
		const std::string        body = lib.substr(begin, end - begin);
		std::vector<std::string> sql;
		const std::regex         field("'\"([a-z_]+)\":', js\\(");
		for (auto it = std::sregex_iterator(body.begin(), body.end(), field); it != std::sregex_iterator(); ++it) {
			sql.push_back((*it)[1].str());
		}
		TEST_ASSERT_EQUALS(cpp.size(), 17u);
		TEST_ASSERT(cpp == sql);
		// the first link hashes after 32 zero bytes, as the SQL's UNHEX(REPEAT('00', 32))
		TEST_ASSERT(body.find("UNHEX(REPEAT('00', 32))") != std::string::npos);
		TEST_ASSERT(hs::audit::ChainHash("", "x") == hs::audit::ChainHash(std::string(32, '\0'), "x"));
	}

	void RoutesTest()
	{
		bool get = false, post = false;
		for (const auto& r : hs::control::api::DumpRoutes()) {
			const auto key = r["method"].get<std::string>() + " " + r["path"].get<std::string>();
			if (key == "GET backups") {
				get = r["access"] == "session" && r["permissions"] == json::array({"backups.read"});
			}
			if (key == "POST backups/run") {
				post = r["access"] == "session" && r["permissions"] == json::array({"backups.run"});
			}
		}
		TEST_ASSERT(get);
		TEST_ASSERT(post);
	}

	void MigrationTest()
	{
		const ManifestEntry* e = nullptr;
		for (const auto& m : manifest_entries_custom) {
			if (m.description == "2026_12_14_hs_backup_runs") {
				e = &m;
			}
		}
		TEST_ASSERT(e != nullptr);
		if (!e) {
			return;
		}
		TEST_ASSERT(e->version <= CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(e->phase == MigrationPhase::Expand);
		TEST_ASSERT(!e->content_schema_update); // the player schema
		TEST_ASSERT(e->sql.find("CREATE TABLE IF NOT EXISTS `hs_backup_runs`") != std::string::npos);
		TEST_ASSERT(e->sql.find("UNIQUE KEY `pending` (`pending`)") != std::string::npos);
		for (const char* col : {"`kind`", "`state`", "`pending`", "`requested_by`", "`requested_at`", "`started_at`",
		                        "`ended_at`", "`updated_at`", "`ok`", "`detail`"}) {
			TEST_ASSERT(e->sql.find(col) != std::string::npos);
		}
	}
};

// The backup container's shell tests (no database, no network): config parsing (no cloud targets), dump retention,
// the stream's start and gap decisions, the GTID continuity check, the rsync copy's delete limit.
#ifndef _WIN32
class BackupScriptsTest : public Test::Suite {
public:
	BackupScriptsTest() { TEST_ADD(BackupScriptsTest::ShellTest); }

private:
	void ShellTest()
	{
		const std::string script = std::string(HS_SOURCE_DIR) + "/utils/backup/tests/run_tests.sh";
		const std::string cmd    = "bash '" + script + "' 2>&1";
		FILE*             p      = popen(cmd.c_str(), "r");
		TEST_ASSERT(p != nullptr);
		if (!p) {
			return;
		}
		std::string out;
		char        buf[512];
		while (fgets(buf, sizeof(buf), p)) {
			out += buf;
		}
		const int rc = pclose(p);
		const bool ok = rc == 0;
		if (!ok) {
			std::printf("%s\n", out.c_str());
		}
		TEST_ASSERT(ok);
		TEST_ASSERT(out.find(" passed, 0 failed") != std::string::npos);
	}
};
#endif
