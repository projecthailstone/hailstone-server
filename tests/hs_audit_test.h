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

// common/hs_audit (docs/server/management.md, "The audit log", slice 2): canonical JSON, sealing in id order, a
// late row sealed at the head, chain verification, a break detected, an old unsealed row reported.

#include "common/hs_audit.h"
#include "cppunit/cpptest.h"

#include "sodium.h"

#include <string>
#include <vector>

class HsAuditTest : public Test::Suite {
public:
	HsAuditTest()
	{
		TEST_ADD(HsAuditTest::CanonicalJsonTest);
		TEST_ADD(HsAuditTest::ChainHashTest);
		TEST_ADD(HsAuditTest::SealOrderTest);
		TEST_ADD(HsAuditTest::LateRowTest);
		TEST_ADD(HsAuditTest::VerifyTest);
		TEST_ADD(HsAuditTest::BreakTest);
		TEST_ADD(HsAuditTest::OldUnsealedTest);
		TEST_ADD(HsAuditTest::SqlTest);
		TEST_ADD(HsAuditTest::CleanTextTest);
		TEST_ADD(HsAuditTest::ResultTest);
	}

private:
	using Row = hs::audit::Row;

	static Row MakeRow(uint64_t id, const std::string& at, const std::string& action)
	{
		Row r;
		r.id          = id;
		r.at          = at;
		r.source      = "web";
		r.admin_id    = "1";
		r.admin_name  = "boss";
		r.role        = "owner";
		r.request_id  = "0123456789abcdef";
		r.action      = action;
		r.result      = "ok";
		r.target_type = "hs_admin_accounts";
		r.target_key  = "{\"id\":1}";
		r.message     = "";
		return r;
	}

	// Applies a plan to rows (what the sealer's UPDATE does).
	static void Apply(std::vector<Row>& rows, const std::vector<hs::audit::Seal>& seals)
	{
		for (const auto& s : seals) {
			for (auto& r : rows) {
				if (r.id == s.id) {
					r.seal_seq = s.seal_seq;
					r.hash     = s.hash;
				}
			}
		}
	}

	void CanonicalJsonTest()
	{
		Row r = MakeRow(7, "2026-12-12 10:00:00.123456", "auth.login");
		r.before = std::string("a\"b\\c\n\x01", 7);
		r.after  = "caf\xc3\xa9 \xff"; // UTF-8 and a stray byte: copied as they are
		// Names in order, every value a string or null; seal_seq null until sealed.
		const std::string want =
			"{\"action\":\"auth.login\",\"admin_id\":\"1\",\"admin_name\":\"boss\",\"after\":\"caf\xc3\xa9 \xff\","
			"\"at\":\"2026-12-12 10:00:00.123456\",\"before\":\"a\\\"b\\\\c\\u000a\\u0001\",\"changeset_id\":null,"
			"\"content_version\":null,\"id\":\"7\",\"message\":\"\",\"request_id\":\"0123456789abcdef\","
			"\"result\":\"ok\",\"role\":\"owner\",\"seal_seq\":null,\"source\":\"web\","
			"\"target_key\":\"{\\\"id\\\":1}\",\"target_type\":\"hs_admin_accounts\"}";
		TEST_ASSERT_EQUALS(want, hs::audit::CanonicalJson(r));

		r.seal_seq = 3;
		TEST_ASSERT(hs::audit::CanonicalJson(r).find("\"seal_seq\":\"3\"") != std::string::npos);
		// NULL and the empty string differ.
		Row a = MakeRow(1, "x", "a");
		Row b = a;
		a.message = std::nullopt;
		TEST_ASSERT(hs::audit::CanonicalJson(a) != hs::audit::CanonicalJson(b));
	}

	void ChainHashTest()
	{
		// The first link hashes 32 zero bytes before the canonical text.
		std::string data(32, '\0');
		data += "{}";
		std::string want(32, '\0');
		crypto_hash_sha256(
			reinterpret_cast<unsigned char*>(want.data()), reinterpret_cast<const unsigned char*>(data.data()), data.size()
		);
		TEST_ASSERT(hs::audit::ChainHash("", "{}") == want);
		TEST_ASSERT(hs::audit::ChainHash(want, "{}") != want);
		TEST_ASSERT_EQUALS(size_t(32), hs::audit::ChainHash(want, "{}").size());
	}

	void SealOrderTest()
	{
		std::vector<Row> rows = {MakeRow(1, "2026-12-12 10:00:00.000000", "a"),
		                         MakeRow(2, "2026-12-12 10:00:01.000000", "b"),
		                         MakeRow(5, "2026-12-12 10:00:02.000000", "c")};
		auto seals = hs::audit::PlanSeal(0, "", rows);
		TEST_ASSERT_EQUALS(size_t(3), seals.size());
		TEST_ASSERT_EQUALS(uint64_t(1), seals[0].id);
		TEST_ASSERT_EQUALS(uint64_t(1), seals[0].seal_seq);
		TEST_ASSERT_EQUALS(uint64_t(5), seals[2].id);
		TEST_ASSERT_EQUALS(uint64_t(3), seals[2].seal_seq);
		// Each link covers the previous hash and the row with its seal_seq.
		Row first     = rows[0];
		first.seal_seq = 1;
		TEST_ASSERT(seals[0].hash == hs::audit::ChainHash("", hs::audit::CanonicalJson(first)));
		Row second     = rows[1];
		second.seal_seq = 2;
		TEST_ASSERT(seals[1].hash == hs::audit::ChainHash(seals[0].hash, hs::audit::CanonicalJson(second)));

		// Continuing after a head.
		auto more = hs::audit::PlanSeal(3, seals[2].hash, {MakeRow(6, "t", "d")});
		TEST_ASSERT_EQUALS(uint64_t(4), more[0].seal_seq);
	}

	void LateRowTest()
	{
		// Row 3 committed late (a long transaction): 1, 2 and 4 are sealed first; 3 goes on at the head.
		std::vector<Row> rows = {MakeRow(1, "t1", "a"), MakeRow(2, "t2", "b"), MakeRow(3, "t3", "late"),
		                         MakeRow(4, "t4", "c")};
		std::vector<Row> first_pass = {rows[0], rows[1], rows[3]};
		auto             s1         = hs::audit::PlanSeal(0, "", first_pass);
		Apply(rows, s1);
		TEST_ASSERT(!rows[2].seal_seq);
		auto s2 = hs::audit::PlanSeal(3, s1.back().hash, {rows[2]});
		Apply(rows, s2);
		TEST_ASSERT_EQUALS(uint64_t(4), *rows[2].seal_seq);

		// The chain follows seal_seq, not id.
		std::vector<Row> by_seq = {rows[0], rows[1], rows[3], rows[2]};
		hs::audit::ChainVerifier v;
		TEST_ASSERT(v.Feed(by_seq));
		TEST_ASSERT_EQUALS(uint64_t(4), v.Checked());
	}

	void VerifyTest()
	{
		std::vector<Row> rows;
		for (uint64_t i = 1; i <= 10; ++i) {
			rows.push_back(MakeRow(i, "t", "a"));
		}
		Apply(rows, hs::audit::PlanSeal(0, "", rows));
		// In two batches, as Verify reads them.
		hs::audit::ChainVerifier v;
		TEST_ASSERT(v.Feed({rows.begin(), rows.begin() + 4}));
		TEST_ASSERT(v.Feed({rows.begin() + 4, rows.end()}));
		TEST_ASSERT(v.Ok());
		TEST_ASSERT_EQUALS(uint64_t(10), v.HeadSeq());
		TEST_ASSERT_EQUALS(uint64_t(0), v.BreakSeq());
	}

	void BreakTest()
	{
		std::vector<Row> rows;
		for (uint64_t i = 1; i <= 5; ++i) {
			rows.push_back(MakeRow(i, "t", "a"));
		}
		Apply(rows, hs::audit::PlanSeal(0, "", rows));

		// A changed value after sealing.
		auto edited       = rows;
		edited[2].message = "rewritten";
		hs::audit::ChainVerifier v;
		TEST_ASSERT(!v.Feed(edited));
		TEST_ASSERT_EQUALS(uint64_t(3), v.BreakSeq());
		TEST_ASSERT_EQUALS(uint64_t(3), v.BreakId());
		TEST_ASSERT_EQUALS(uint64_t(2), v.Checked());

		// A deleted row: a gap in seal_seq.
		auto gap = rows;
		gap.erase(gap.begin() + 1);
		hs::audit::ChainVerifier g;
		TEST_ASSERT(!g.Feed(gap));
		TEST_ASSERT_EQUALS(uint64_t(2), g.BreakSeq());

		// A rehashed row (someone recomputed its own hash but not the next link's).
		auto rehashed       = rows;
		rehashed[1].message = "forged";
		rehashed[1].hash    = hs::audit::ChainHash(rows[0].hash, hs::audit::CanonicalJson(rehashed[1]));
		hs::audit::ChainVerifier h;
		TEST_ASSERT(!h.Feed(rehashed));
		TEST_ASSERT_EQUALS(uint64_t(3), h.BreakSeq());
	}

	void OldUnsealedTest()
	{
		std::vector<Row> rows = {MakeRow(4, "2026-12-12 09:00:00.000000", "a"),
		                         MakeRow(9, "2026-12-12 10:30:00.000000", "b"),
		                         MakeRow(2, "2026-12-12 08:00:00.500000", "c")};
		rows[0].seal_seq = 1; // sealed: never reported
		auto old = hs::audit::OldUnsealed(rows, "2026-12-12 10:00:00.000000");
		TEST_ASSERT_EQUALS(size_t(1), old.size());
		TEST_ASSERT_EQUALS(uint64_t(2), old[0]);
		TEST_ASSERT(hs::audit::OldUnsealed(rows, "2026-12-12 07:00:00.000000").empty());
	}

	void CleanTextTest()
	{
		using hs::audit::CleanText;
		// Valid UTF-8 passes; a cut never splits a character.
		TEST_ASSERT_EQUALS(std::string("caf\xc3\xa9"), CleanText("caf\xc3\xa9"));
		TEST_ASSERT_EQUALS(std::string("caf"), CleanText("caf\xc3\xa9", 4));
		TEST_ASSERT_EQUALS(std::string("\xf0\x9f\x98\x80"), CleanText("\xf0\x9f\x98\x80x", 4));
		TEST_ASSERT_EQUALS(std::string(63, 'a'), CleanText(std::string(63, 'a') + "\xc3\xa9", 64));
		// Invalid bytes become '?': a lone lead byte, a stray continuation, an overlong form, a surrogate, 0xff.
		TEST_ASSERT_EQUALS(std::string("a?"), CleanText("a\xc3"));
		TEST_ASSERT_EQUALS(std::string("?b"), CleanText("\x80" "b"));
		TEST_ASSERT_EQUALS(std::string("??"), CleanText("\xc0\xaf"));
		TEST_ASSERT_EQUALS(std::string("???"), CleanText("\xed\xa0\x80"));
		TEST_ASSERT_EQUALS(std::string("x?y"), CleanText("x\xffy"));
	}

	void ResultTest()
	{
		TEST_ASSERT(hs::audit::ValidResult("ok"));
		TEST_ASSERT(hs::audit::ValidResult("denied"));
		TEST_ASSERT(hs::audit::ValidResult("failed"));
		TEST_ASSERT(hs::audit::ValidResult("requested"));
		TEST_ASSERT(hs::audit::ValidResult("unknown"));
		TEST_ASSERT(!hs::audit::ValidResult("refused"));
	}

	void SqlTest()
	{
		// The table is made when missing and named bare (the logs schema is added by hs::db::QualifyTables).
		const auto sql = hs::audit::CreateTableSql();
		TEST_ASSERT(sql.find("CREATE TABLE IF NOT EXISTS `hs_audit_log`") == 0);
		TEST_ASSERT(sql.find("UNIQUE KEY `seal_seq`") != std::string::npos);
		TEST_ASSERT(sql.find("ENUM('ok','denied','failed','requested','unknown')") != std::string::npos);
		TEST_ASSERT(sql.find("`hash` BINARY(32) NULL") != std::string::npos);
		TEST_ASSERT(hs::audit::SelectExactColumns().find("HEX(`before`)") != std::string::npos);
	}
};
