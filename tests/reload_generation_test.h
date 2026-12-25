#pragma once

// Reload generations (docs/server/hot-patch-ops.md 9.2, slice D5-8; common/hs_reload_generation.h): the wire form,
// the table's statements, world's counter, the zone's tracker (duplicates, gaps, processing out of order) and the
// catch-up a zone runs after a move, a load in place or a new world link; the zone record carries the generation.

#include "common/database/db_roles.h"
#include "common/hs_content_invalidate.h"
#include "common/hs_reload_generation.h"
#include "common/server_reload_types.h"
#include "common/servertalk.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>

class ReloadGenerationTest : public Test::Suite {
public:
	ReloadGenerationTest()
	{
		TEST_ADD(ReloadGenerationTest::WireTest);
		TEST_ADD(ReloadGenerationTest::WireRefusedTest);
		TEST_ADD(ReloadGenerationTest::NumbersTest);
		TEST_ADD(ReloadGenerationTest::ReceiptVersionTest);
		TEST_ADD(ReloadGenerationTest::ReceiptMatrixTest);
		TEST_ADD(ReloadGenerationTest::SqlTest);
		TEST_ADD(ReloadGenerationTest::BookTest);
		TEST_ADD(ReloadGenerationTest::KindsTest);
		TEST_ADD(ReloadGenerationTest::DuplicateTest);
		TEST_ADD(ReloadGenerationTest::OutOfOrderTest);
		TEST_ADD(ReloadGenerationTest::ProcessedCoverageTest);
		TEST_ADD(ReloadGenerationTest::GapTest);
		TEST_ADD(ReloadGenerationTest::PendingNotInStateTest);
		TEST_ADD(ReloadGenerationTest::MoveTargetTest);
		TEST_ADD(ReloadGenerationTest::MoveForwardedTest);
		TEST_ADD(ReloadGenerationTest::ActionAboveStateTest);
		TEST_ADD(ReloadGenerationTest::ReconnectTest);
		TEST_ADD(ReloadGenerationTest::OlderFileTest);
		TEST_ADD(ReloadGenerationTest::PrunedTest);
		TEST_ADD(ReloadGenerationTest::UnknownTest);
		TEST_ADD(ReloadGenerationTest::ZoneRecordTest);
		TEST_ADD(ReloadGenerationTest::StaticDataHeldTest);
		TEST_ADD(ReloadGenerationTest::DoneCarriedTest);
		TEST_ADD(ReloadGenerationTest::RegressionTest);
		TEST_ADD(ReloadGenerationTest::UnknownPendingTest);
		TEST_ADD(ReloadGenerationTest::HostLevelTest);
		TEST_ADD(ReloadGenerationTest::NamedTest);
		TEST_ADD(ReloadGenerationTest::InvalidateWireTest);
		TEST_ADD(ReloadGenerationTest::InvalidateCatchUpTest);
	}

private:
	using Row = hs::reload_gen::Row;

	static Row R(uint64_t g, int type, int32_t opt = 0)
	{
		Row r;
		r.generation = g;
		r.type       = type;
		r.opt_param  = opt;
		r.by         = "gm";
		return r;
	}

	static ServerReload::Request Req(int type)
	{
		ServerReload::Request r;
		r.type           = type;
		r.reload_at_unix = 1765584000;
		r.opt_param      = -7;
		std::strcpy(r.gm_name, "Gmone");
		return r;
	}

	void WireTest()
	{
		namespace rg = hs::reload_gen;
		const auto bytes = rg::Encode(42, Req(ServerReload::Type::Quests));
		TEST_ASSERT_EQUALS(bytes.size(), 13u + sizeof(ServerReload::Request));
		rg::Numbered n;
		std::string  error;
		TEST_ASSERT_MSG(rg::Decode(bytes.data(), bytes.size(), n, error), error.c_str());
		const auto &r = n.request;
		TEST_ASSERT_EQUALS(n.generation, 42u);
		TEST_ASSERT_EQUALS(n.kind, static_cast<int>(ServerReload::Type::Quests));
		TEST_ASSERT_EQUALS(r.type, static_cast<int>(ServerReload::Type::Quests));
		TEST_ASSERT_EQUALS(r.opt_param, -7);
		TEST_ASSERT_EQUALS(r.reload_at_unix, 1765584000);
		TEST_ASSERT_EQUALS(std::string(r.gm_name), std::string("Gmone"));

		// a shorter request (an older build's struct) is read with defaults for the rest
		std::string shorter = bytes.substr(0, 13 + 4);
		const uint32_t four = 4;
		std::memcpy(shorter.data() + 9, &four, 4); // little-endian hosts only (as servertalk itself)
		TEST_ASSERT_MSG(rg::Decode(shorter.data(), shorter.size(), n, error), error.c_str());
		TEST_ASSERT_EQUALS(r.type, static_cast<int>(ServerReload::Type::Quests));
		TEST_ASSERT_EQUALS(r.opt_param, 0);
		TEST_ASSERT_EQUALS(r.gm_name[0], '\0');

		TEST_ASSERT_EQUALS(ServerOP_HsReloadGeneration, 0x47B6);
		TEST_ASSERT(SERVERTALK_VERSION >= rg::kServertalk);
	}

	void WireRefusedTest()
	{
		namespace rg = hs::reload_gen;
		rg::Numbered n;
		std::string  error;
		auto bytes = rg::Encode(7, Req(ServerReload::Type::Rules));
		TEST_ASSERT(!rg::Decode(bytes.data(), 12, n, error)); // shorter than the header
		TEST_ASSERT(!rg::Decode(nullptr, 0, n, error));
		auto bad = bytes;
		bad[0]   = 3; // a later format
		TEST_ASSERT(!rg::Decode(bad.data(), bad.size(), n, error));
		TEST_ASSERT(error.find("format 3") != std::string::npos);
		TEST_ASSERT(!rg::Decode(bytes.data(), bytes.size() - 1, n, error)); // the length does not match
		auto zero = rg::Encode(0, Req(ServerReload::Type::Rules));
		TEST_ASSERT(!rg::Decode(zero.data(), zero.size(), n, error));
		// an unterminated gm name is cut
		auto req = Req(ServerReload::Type::Rules);
		std::memset(req.gm_name, 'x', sizeof(req.gm_name));
		auto full = rg::Encode(9, req);
		TEST_ASSERT(rg::Decode(full.data(), full.size(), n, error));
		TEST_ASSERT_EQUALS(std::strlen(n.request.gm_name), sizeof(n.request.gm_name) - 1);
	}

	void NumbersTest()
	{
		namespace rg = hs::reload_gen;
		TEST_ASSERT_EQUALS(rg::HistoryOrDefault(0, false), 256);
		TEST_ASSERT_EQUALS(rg::HistoryOrDefault(1000, true), 1000);
		TEST_ASSERT_EQUALS(rg::HistoryOrDefault(3, true), 256);
		TEST_ASSERT_EQUALS(rg::HistoryOrDefault(-1, true), 256);
		TEST_ASSERT_EQUALS(rg::HistoryOrDefault(10000000, true), 256);
		// step5-plan.md 1.6: a runtime table, so a split server keeps it in the runtime schema
		TEST_ASSERT(hs::db::TableRole("hs_reload_generations") == hs::db::Role::Runtime);
	}

	void ReceiptVersionTest()
	{
		namespace rg = hs::reload_gen;
		TEST_ASSERT_EQUALS(SERVERTALK_VERSION, rg::kLogsReceiptServertalk);
		TEST_ASSERT(rg::ReportsReceipt(ServerReload::Type::Rules, rg::kServertalk));
		TEST_ASSERT(!rg::ReportsReceipt(ServerReload::Type::Rules, rg::kServertalk - 1));
		TEST_ASSERT(rg::ReportsReceipt(ServerReload::Type::Logs, rg::kLogsReceiptServertalk));
		TEST_ASSERT(!rg::ReportsReceipt(ServerReload::Type::Logs, rg::kLogsReceiptServertalk - 1));
		TEST_ASSERT(!rg::ReportsReceipt(ServerReload::Type::Loot, rg::kLogsReceiptServertalk));
	}

	void ReceiptMatrixTest()
	{
		namespace rg = hs::reload_gen;
		using T = ServerReload::Type;
		// every type at peer versions 2, 3 and 4: only Rules reports at 3+, only Logs at 4+, the rest never
		for (const int version : {2, 3, 4}) {
			for (int type = T::ReloadTypeNone; type < T::Max; ++type) {
				const bool expect =
				    (type == static_cast<int>(T::Rules) && version >= rg::kServertalk) ||
				    (type == static_cast<int>(T::Logs) && version >= rg::kLogsReceiptServertalk);
				TEST_ASSERT_MSG(rg::ReportsReceipt(static_cast<T>(type), version) == expect,
					(ServerReload::GetName(type) + " at servertalk " + std::to_string(version)).c_str());
			}
		}
	}

	void SqlTest()
	{
		namespace rg = hs::reload_gen;
		TEST_ASSERT(std::string(rg::kCreateSql).find("CREATE TABLE IF NOT EXISTS `hs_reload_generations`") !=
			std::string::npos);
		TEST_ASSERT(std::string(rg::kCreateSql).find("PRIMARY KEY (`generation`)") != std::string::npos);
		auto row = R(12, ServerReload::Type::Quests);
		row.by   = "O'Brien\\ `x`";
		const auto ins = rg::InsertSql(row);
		TEST_ASSERT(ins.find("VALUES (12, 22, 'Quest', 0, NOW(3), 'OBrien x', '', 0, NULL, NULL)") != std::string::npos);
		Row named      = R(13, ServerReload::Type::Quests);
		named.zone     = "qey'nos2,";
		named.instance = 4;
		TEST_ASSERT(rg::InsertSql(named).find("'gm', 'qeynos2', 4, NULL, NULL)") != std::string::npos);
		Row inv           = R(14, rg::kContentInvalidate);
		inv.repop_zones   = "qeynos2,freport";
		inv.payload       = std::string("\x00\xff\x10", 3);
		const auto inv_sql = rg::InsertSql(inv);
		TEST_ASSERT(inv_sql.find("VALUES (14, 1000, 'Content Invalidation', 0, NOW(3), 'gm', '', 0, "
			"'qeynos2,freport', X'00FF10')") != std::string::npos);
		std::string back;
		TEST_ASSERT(rg::FromHex("00FF10", back) && back == inv.payload);
		TEST_ASSERT(rg::FromHex("00ff10", back) && back == inv.payload);
		TEST_ASSERT(!rg::FromHex("0", back));
		TEST_ASSERT(!rg::FromHex("0g", back));
		TEST_ASSERT_EQUALS(rg::CleanBy(std::string(100, 'a')).size(), 64u);
		TEST_ASSERT_EQUALS(rg::CleanBy("a\nb\x01" "c"), std::string("abc"));
		TEST_ASSERT(rg::PruneSql(256, 256).empty());
		TEST_ASSERT(rg::PruneSql(10, 256).empty());
		TEST_ASSERT_EQUALS(rg::PruneSql(300, 256),
			std::string("DELETE FROM `hs_reload_generations` WHERE `generation` <= 44"));
		TEST_ASSERT_EQUALS(rg::SelectSinceSql(5, 100),
			std::string("SELECT `generation`, `kind`, `opt_param`, `sent_by`, `zone`, `instance_id`, `repop_zones`, "
			            "HEX(`payload`) FROM `hs_reload_generations` WHERE `generation` > 5 ORDER BY `generation` "
			            "LIMIT 100"));
		// the split server qualifies the table to the runtime schema
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(rg::kSelectMaxSql, out));
		TEST_ASSERT(out.find("`peq_runtime`.`hs_reload_generations`") != std::string::npos);
		hs::db::Configure("", "");
	}

	void BookTest()
	{
		hs::reload_gen::Book b;
		TEST_ASSERT_EQUALS(b.Next(0), 1u);
		TEST_ASSERT_EQUALS(b.Next(41), 42u); // a new leader goes on from the table
		b.Numbered(42);
		TEST_ASSERT_EQUALS(b.Next(0), 43u); // the table could not have gone back; this world's own counter holds
		TEST_ASSERT_EQUALS(b.Next(50), 51u); // another world numbered meanwhile
		b.Numbered(10);
		TEST_ASSERT_EQUALS(b.Last(), 42u);
	}

	void KindsTest()
	{
		namespace rg = hs::reload_gen;
		using T = ServerReload::Type;
		TEST_ASSERT(rg::IsAction(T::WorldRepop));
		TEST_ASSERT(rg::IsAction(T::Doors));
		TEST_ASSERT(!rg::IsAction(T::Quests));
		TEST_ASSERT(!rg::IsAction(T::Rules));
		using V = std::vector<int>;
		TEST_ASSERT(rg::CatchUpTypes(T::Rules, true) == V{T::Rules});            // idempotent: always
		TEST_ASSERT(rg::CatchUpTypes(T::WorldRepop, false) == V{T::WorldRepop});
		TEST_ASSERT(rg::CatchUpTypes(T::WorldRepop, true) == V{T::Quests});      // its quests part only
		TEST_ASSERT(rg::CatchUpTypes(T::QuestsTimerReset, true) == V{T::Quests});
		TEST_ASSERT(rg::CatchUpTypes(T::Traps, true).empty());
		TEST_ASSERT(rg::CatchUpTypes(0, false).empty());
		TEST_ASSERT(rg::CatchUpTypes(T::Max, false).empty());
		TEST_ASSERT(rg::CatchUpTypes(rg::kContentInvalidate, true) == V{rg::kContentInvalidate});
		TEST_ASSERT(rg::Covers(T::WorldRepop, T::Quests));
		TEST_ASSERT(rg::Covers(T::Objects, T::Doors));
		TEST_ASSERT(rg::Covers(T::StaticZoneData, T::ZonePoints)); // ReloadStaticData re-reads them
		TEST_ASSERT(!rg::Covers(T::ZonePoints, T::StaticZoneData));
		TEST_ASSERT(rg::Covers(rg::kContentInvalidate, rg::kContentInvalidate));
		TEST_ASSERT(!rg::Covers(T::Quests, T::QuestsTimerReset));
		TEST_ASSERT(!rg::Covers(T::Rules, T::Quests));
	}

	void DuplicateTest()
	{
		hs::reload_gen::Tracker t;
		t.Boot(10);
		TEST_ASSERT(!t.Accept(10, ServerReload::Type::Quests)); // read at boot
		TEST_ASSERT(t.Accept(11, ServerReload::Type::Quests));
		TEST_ASSERT(!t.Accept(11, ServerReload::Type::Quests)); // queued already (the move's forward and world's own)
		TEST_ASSERT(!t.CatchUpDue());
		t.Processed(ServerReload::Type::Quests);
		TEST_ASSERT_EQUALS(t.Floor(), 11u);
		TEST_ASSERT(!t.Accept(11, ServerReload::Type::Quests)); // run already
		TEST_ASSERT_EQUALS(t.PendingCount(), 0u);
	}

	void OutOfOrderTest()
	{
		hs::reload_gen::Tracker t;
		t.Boot(10);
		TEST_ASSERT(t.Accept(11, ServerReload::Type::Quests));
		TEST_ASSERT(t.Accept(12, ServerReload::Type::Rules));
		TEST_ASSERT(t.Accept(13, ServerReload::Type::Quests));
		t.Processed(ServerReload::Type::Rules); // the queue runs by type, not by generation
		TEST_ASSERT_EQUALS(t.Floor(), 10u);
		TEST_ASSERT(*t.StateGeneration() == 10u);
		t.Processed(ServerReload::Type::Quests); // one run covers 11 and 13
		TEST_ASSERT_EQUALS(t.Floor(), 13u);
		TEST_ASSERT_EQUALS(t.PendingCount(), 0u);
		// an unnumbered reload (a local #reload, a content publish) covers the queued numbered ones of its type
		TEST_ASSERT(t.Accept(14, ServerReload::Type::Quests));
		t.Processed(ServerReload::Type::WorldRepop); // a repop reloads quests too
		TEST_ASSERT_EQUALS(t.Floor(), 14u);
	}

	void ProcessedCoverageTest()
	{
		using namespace hs::reload_gen;
		Tracker t;
		t.Boot(50);
		TEST_ASSERT(t.Accept(51, ServerReload::Type::Loot));
		TEST_ASSERT(t.Accept(52, ServerReload::Type::Rules));
		TEST_ASSERT(t.Processed(ServerReload::Type::Rules) == std::vector<uint64_t>{52});
		TEST_ASSERT_EQUALS(t.Floor(), 50u); // Rules ran, but the older Loot generation is pending.
		TEST_ASSERT(t.Processed(ServerReload::Type::Loot) == std::vector<uint64_t>{51});
		TEST_ASSERT_EQUALS(t.Floor(), 52u); // The Loot run advances the floor across 52; it did not run Rules.

		Tracker coalesced;
		coalesced.Boot(70);
		TEST_ASSERT(coalesced.Accept(71, ServerReload::Type::Rules));
		TEST_ASSERT(coalesced.Accept(72, ServerReload::Type::Rules));
		TEST_ASSERT(coalesced.Processed(ServerReload::Type::Rules) == std::vector<uint64_t>({71, 72}));
		TEST_ASSERT_EQUALS(coalesced.Floor(), 72u);

		Tracker failed;
		failed.Boot(80);
		TEST_ASSERT(failed.Accept(81, ServerReload::Type::Rules));
		TEST_ASSERT(failed.Processed(ServerReload::Type::Rules, false) == std::vector<uint64_t>{81});
		TEST_ASSERT_EQUALS(failed.Floor(), 80u);
		TEST_ASSERT_EQUALS(failed.PendingCount(), 1u);
		TEST_ASSERT(failed.Processed(ServerReload::Type::Rules) == std::vector<uint64_t>{81});
		TEST_ASSERT_EQUALS(failed.Floor(), 81u);
		TEST_ASSERT_EQUALS(failed.PendingCount(), 0u);
	}

	void GapTest()
	{
		hs::reload_gen::Tracker t;
		t.Boot(10);
		TEST_ASSERT(t.Accept(13, ServerReload::Type::Rules)); // 11 and 12 never came
		TEST_ASSERT(t.CatchUpDue());
		t.Processed(ServerReload::Type::Rules);
		TEST_ASSERT_EQUALS(t.Floor(), 10u); // held below the gap
		TEST_ASSERT_EQUALS(t.CatchUpFrom(), 10u);
		const auto c = t.Plan({R(11, ServerReload::Type::Quests), R(12, ServerReload::Type::Doors), R(13,
			ServerReload::Type::Rules)}, 13);
		TEST_ASSERT_EQUALS(c.apply.size(), 2u); // quests and the doors; 13 ran already
		TEST_ASSERT_EQUALS(c.apply[0].type, static_cast<int>(ServerReload::Type::Quests));
		TEST_ASSERT_EQUALS(c.apply[1].type, static_cast<int>(ServerReload::Type::Doors));
		TEST_ASSERT_EQUALS(c.skipped, 1u);
		TEST_ASSERT_EQUALS(c.missing, 0u);
		TEST_ASSERT(!t.CatchUpDue());
		TEST_ASSERT_EQUALS(t.Floor(), 10u);
		t.Processed(ServerReload::Type::Doors);
		t.Processed(ServerReload::Type::Quests);
		TEST_ASSERT_EQUALS(t.Floor(), 13u);
	}

	// A state taken while a numbered reload waits in the queue (the stagger, or a frozen source) carries the generation
	// below it, so the target runs it.
	void PendingNotInStateTest()
	{
		hs::reload_gen::Tracker t;
		t.Boot(20);
		TEST_ASSERT(t.Accept(21, ServerReload::Type::WorldRepop));
		TEST_ASSERT(*t.StateGeneration() == 20u);
		hs::reload_gen::Tracker target;
		target.Boot(21); // booted after 21 was sent: its data has it; its entities come from the state
		target.Landed(*t.StateGeneration());
		const auto c = target.Plan({R(21, ServerReload::Type::WorldRepop)}, 21);
		TEST_ASSERT_EQUALS(c.apply.size(), 1u);
		TEST_ASSERT_EQUALS(c.apply[0].type, static_cast<int>(ServerReload::Type::WorldRepop));
	}

	// The case D5-8 is for: the target booted (its data at 5), the source ran 6-8 (its state at 8), and 9 was sent
	// while the zone was between the two (the shadow dropped it, the source never got it).
	void MoveTargetTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker target;
		target.Boot(5);
		target.Landed(8);
		TEST_ASSERT(target.CatchUpDue());
		TEST_ASSERT_EQUALS(target.CatchUpFrom(), 5u);
		const auto c = target.Plan({R(6, T::Quests), R(7, T::WorldRepop), R(8, T::Rules, 3), R(9, T::Quests)}, 9);
		// the repop at 7 is in the state (not run again), but its quest reload is not in the target's data; the rules
		// (idempotent) are read again; 6, 7 and 9 become one quests reload
		TEST_ASSERT_EQUALS(c.apply.size(), 2u);
		TEST_ASSERT_EQUALS(c.apply[0].type, static_cast<int>(T::Rules));
		TEST_ASSERT_EQUALS(c.apply[0].opt_param, 3);
		TEST_ASSERT_EQUALS(c.apply[1].type, static_cast<int>(T::Quests));
		TEST_ASSERT_EQUALS(c.apply[1].generation, 9u);
		TEST_ASSERT_EQUALS(c.newest, 9u);
		TEST_ASSERT_EQUALS(c.missing, 0u);
		TEST_ASSERT(*target.StateGeneration() < 9u); // not before they ran
		target.Processed(T::Quests);
		target.Processed(T::Rules);
		TEST_ASSERT(*target.StateGeneration() == 9u);
		TEST_ASSERT(!target.Accept(9, T::Quests)); // world's own copy, after the gate: dropped
		TEST_ASSERT(target.Accept(10, T::Quests));
	}

	// The held source forwards what world sent it during the freeze; it may come before or after the catch-up.
	void MoveForwardedTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker target;
		target.Boot(9);
		target.Landed(8);
		TEST_ASSERT(target.Accept(10, T::WorldRepop)); // forwarded before the catch-up ran
		TEST_ASSERT(target.Accept(9, T::Doors));       // forwarded: the source held it, unrun
		const auto c = target.Plan({R(9, T::Doors), R(10, T::WorldRepop), R(11, T::Titles)}, 11);
		TEST_ASSERT_EQUALS(c.apply.size(), 1u); // 9 and 10 are queued already
		TEST_ASSERT_EQUALS(c.apply[0].type, static_cast<int>(T::Titles));
		TEST_ASSERT_EQUALS(c.skipped, 2u);
		TEST_ASSERT(!target.Accept(11, T::Titles)); // forwarded after the catch-up
		target.Processed(T::Titles);
		target.Processed(T::Doors);
		TEST_ASSERT_EQUALS(target.Floor(), 9u);
		target.Processed(T::WorldRepop);
		TEST_ASSERT_EQUALS(target.Floor(), 11u);
	}

	void ActionAboveStateTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker target;
		target.Boot(12);
		target.Landed(12);
		const auto c = target.Plan({R(13, T::WorldWithRespawn), R(14, T::Traps)}, 14);
		TEST_ASSERT_EQUALS(c.apply.size(), 2u);
		TEST_ASSERT_EQUALS(c.apply[0].type, static_cast<int>(T::WorldWithRespawn));
		TEST_ASSERT_EQUALS(c.apply[1].type, static_cast<int>(T::Traps));
	}

	// A zone whose world link was down (world restarted or handed over) catches up at the new world's hello.
	void ReconnectTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker t;
		t.Boot(30);
		t.RequestCatchUp();
		auto c = t.Plan({}, 30);
		TEST_ASSERT(c.apply.empty());
		TEST_ASSERT_EQUALS(t.Floor(), 30u);
		t.RequestCatchUp();
		c = t.Plan({R(31, T::Merchants), R(32, T::Merchants, 5)}, 32);
		TEST_ASSERT_EQUALS(c.apply.size(), 1u);
		TEST_ASSERT_EQUALS(c.apply[0].opt_param, 5); // the newest row of the type
		t.Processed(T::Merchants);
		TEST_ASSERT_EQUALS(t.Floor(), 32u);
	}

	// #zonestate load of an older file: the entities go back to it, so actions since then run again; a reload run on
	// the entities the load replaced does not count.
	void OlderFileTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker t;
		t.Boot(20);
		TEST_ASSERT(t.Accept(21, T::Rules));
		TEST_ASSERT(t.Accept(22, T::Doors));
		t.Processed(T::Doors);
		TEST_ASSERT_EQUALS(t.Floor(), 20u);
		t.Landed(15);
		TEST_ASSERT_EQUALS(t.CatchUpFrom(), 15u);
		const auto c = t.Plan({R(16, T::Quests), R(17, T::Objects), R(21, T::Rules), R(22, T::Doors)}, 22);
		// 21 is still queued; the doors at 22 ran on entities the load replaced, so the static data runs again (17 and
		// 22 are both covered by one run of each type)
		TEST_ASSERT_EQUALS(c.apply.size(), 3u);
		TEST_ASSERT_EQUALS(c.skipped, 1u);
		t.Processed(T::Quests);
		t.Processed(T::Objects); // covers the doors too
		t.Processed(T::Rules);
		TEST_ASSERT_EQUALS(t.Floor(), 22u);
	}

	void PrunedTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker t;
		t.Boot(2);
		t.Landed(2);
		const auto c = t.Plan({R(50, T::Titles), R(52, T::Rules)}, 60);
		TEST_ASSERT_EQUALS(c.missing, 47u + 1u + 8u); // 3-49, 51, 53-60
		TEST_ASSERT_EQUALS(c.apply.size(), 2u);
		t.Processed(T::Titles);
		t.Processed(T::Rules);
		TEST_ASSERT_EQUALS(t.Floor(), 60u);
	}

	void UnknownTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker t;
		t.BootUnknown();
		TEST_ASSERT(!t.Known());
		TEST_ASSERT(!t.StateGeneration());
		TEST_ASSERT(t.Accept(7, T::Quests)); // run as it comes
		TEST_ASSERT(!t.Accept(7, T::Quests)); // but once
		t.Processed(T::Quests);
		t.RequestCatchUp();
		const auto c = t.Plan({}, 42);
		TEST_ASSERT(c.learned);
		TEST_ASSERT(c.apply.empty());
		TEST_ASSERT(*t.StateGeneration() == 42u);
		TEST_ASSERT(!t.Accept(42, T::Quests));

		// a move's target that could not read its boot generation applies every idempotent reload again
		hs::reload_gen::Tracker target;
		target.BootUnknown();
		target.Landed(5);
		TEST_ASSERT_EQUALS(target.CatchUpFrom(), 0u);
		const auto d = target.Plan({R(3, T::Rules), R(4, T::WorldRepop), R(6, T::Doors)}, 6);
		TEST_ASSERT_EQUALS(d.apply.size(), 3u); // the rules, the repop's quests, the doors
	}

	void ZoneRecordTest()
	{
		namespace zs = hs::zone_state;
		zs::ZoneLevelState s;
		s.zone.reload_generation = 77;
		s.zone.reload_done       = {79, 80, 300};
		zs::ZoneLevelState none;
		for (auto *in : {&s, &none}) {
			zs::StateBuilder b;
			zs::AddZoneLevel(b, *in);
			zs::Header h;
			h.zone_id = 202;
			std::string error;
			const std::string blob = b.Finish(h, error, false);
			TEST_ASSERT_MSG(!blob.empty(), error.c_str());
			zs::Blob parsed;
			std::vector<std::string> skipped, dropped;
			zs::ZoneLevelState read;
			TEST_ASSERT_MSG(zs::ParseBlob(blob, parsed, error) && zs::CheckSections(parsed, dropped, error) &&
				zs::ReadZoneLevel(parsed, read, skipped, error), error.c_str());
			TEST_ASSERT(read.zone.reload_generation == in->zone.reload_generation);
			TEST_ASSERT(read.zone.reload_done == in->zone.reload_done);
		}
		// generation 0 is written (a zone that knows it is at 0), absent is not
		zs::ZoneRecord z;
		TEST_ASSERT(zs::EncodeZone(z).empty());
		z.reload_generation = 0;
		TEST_ASSERT(!zs::EncodeZone(z).empty());
		bool minor = false;
		for (const auto &d : zs::kSections) {
			if (d.id == zs::kSectionZone) {
				minor = d.major == 1 && d.minor == 1;
			}
		}
		TEST_ASSERT(minor);
	}
	// Review D5-8 #2: the static data rebuild the state holds still re-read data the state does not carry (zone points,
	// emotes, currencies, veteran rewards, content flags): the target re-reads those, without rebuilding the doors.
	void StaticDataHeldTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker target;
		target.Boot(5);  // the shadow booted
		target.Landed(6); // the source ran #reload static (6) before its final state
		const auto c = target.Plan({R(6, T::StaticZoneData)}, 6);
		std::vector<int> types;
		for (const auto &a : c.apply) {
			types.push_back(a.type);
		}
		std::sort(types.begin(), types.end());
		TEST_ASSERT(types == (std::vector<int>{T::AlternateCurrencies, T::ContentFlags, T::NPCEmotes, T::VeteranRewards,
			T::ZonePoints}));
		TEST_ASSERT_EQUALS(target.Floor(), 6u);  // held: nothing pending
		TEST_ASSERT_EQUALS(target.PendingCount(), 0u);
		// a target that booted after it has it in its data too: nothing
		hs::reload_gen::Tracker late;
		late.Boot(6);
		late.Landed(6);
		TEST_ASSERT(late.Plan({R(6, T::Doors)}, 6).apply.empty());
	}

	// Review D5-8 #4: the queue runs by type, so a higher generation can run before a lower one; the state carries
	// what ran above its generation, and the target does not run it again.
	void DoneCarriedTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker source;
		source.Boot(4);
		TEST_ASSERT(source.Accept(5, T::Variables));
		TEST_ASSERT(source.Accept(6, T::Doors));
		source.Processed(T::Doors); // the map runs Doors (8) before Variables (30)
		TEST_ASSERT(*source.StateGeneration() == 4u);
		TEST_ASSERT(source.StateDone() == (std::vector<uint64_t>{6}));

		hs::reload_gen::Tracker target;
		target.Boot(4);
		target.Landed(*source.StateGeneration(), source.StateDone());
		TEST_ASSERT(*target.StateGeneration() == 4u); // a gather right after the load is the state it loaded
		TEST_ASSERT(target.StateDone() == (std::vector<uint64_t>{6}));
		TEST_ASSERT(!target.Accept(6, T::Doors)); // forwarded or world's own: held
		const auto c = target.Plan({R(5, T::Variables), R(6, T::Doors)}, 6);
		for (const auto &a : c.apply) {
			TEST_ASSERT(a.type != T::Doors && a.type != T::StaticZoneData); // not rebuilt again
		}
		TEST_ASSERT_EQUALS(c.apply.front().type, static_cast<int>(T::Variables));
		TEST_ASSERT_EQUALS(c.apply.size(), 6u); // the variables and the rebuild's data
		target.Processed(T::Variables);
		TEST_ASSERT_EQUALS(target.Floor(), 6u);
	}

	// Review D5-8 #5: the table went back (a runtime schema restored): world numbers below the zones again.
	void RegressionTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker t;
		t.Boot(120);
		TEST_ASSERT(!t.Regressed(120));
		TEST_ASSERT(!t.Regressed(130));
		TEST_ASSERT(!t.Accept(101, T::Quests)); // looks like a duplicate
		TEST_ASSERT(t.Regressed(101));          // but the table's MAX is below the zone
		t.Rebase(100);
		TEST_ASSERT(t.Accept(101, T::Quests));
		t.Processed(T::Quests);
		TEST_ASSERT_EQUALS(t.Floor(), 101u);
		// a duplicate during a move is not a regression
		hs::reload_gen::Tracker m;
		m.Boot(10);
		TEST_ASSERT(m.Accept(11, T::Quests));
		TEST_ASSERT(!m.Accept(11, T::Quests));
		TEST_ASSERT(!m.Regressed(11));
		hs::reload_gen::Tracker unknown;
		unknown.BootUnknown();
		TEST_ASSERT(!unknown.Regressed(0));
	}

	// Review D5-8 #6: a zone that booted without its generation keeps what it accepted meanwhile pending when it
	// learns the newest, so a state gathered before it runs does not claim it.
	void UnknownPendingTest()
	{
		using T = ServerReload::Type;
		hs::reload_gen::Tracker t;
		t.BootUnknown();
		TEST_ASSERT(t.Accept(50, T::WorldRepop)); // in the stagger
		const auto c = t.Plan({}, 50);
		TEST_ASSERT(c.learned);
		TEST_ASSERT(*t.StateGeneration() == 49u);
		TEST_ASSERT_EQUALS(t.PendingCount(), 1u);
		hs::reload_gen::Tracker target;
		target.Boot(50);
		target.Landed(*t.StateGeneration(), t.StateDone());
		const auto d = target.Plan({R(50, T::WorldRepop)}, 50);
		TEST_ASSERT_EQUALS(d.apply.size(), 1u);
		TEST_ASSERT_EQUALS(d.apply[0].type, static_cast<int>(T::WorldRepop)); // the repop is not lost
		t.Processed(T::WorldRepop);
		TEST_ASSERT(*t.StateGeneration() == 50u);
	}

	// Opcode tables remain excluded; host-shared Logs settings are queued during a gap catch-up.
	void HostLevelTest()
	{
		namespace rg = hs::reload_gen;
		using T = ServerReload::Type;
		TEST_ASSERT(rg::CatchUpTypes(T::Opcodes, false).empty());
		TEST_ASSERT(rg::CatchUpTypes(T::Logs, false) == std::vector<int>{T::Logs});
		hs::reload_gen::Tracker target;
		target.Boot(1);
		target.Landed(1);
		const auto c = target.Plan({R(2, T::Opcodes), R(3, T::Logs), R(4, T::Rules)}, 4);
		TEST_ASSERT_EQUALS(c.apply.size(), 2u);
		TEST_ASSERT_EQUALS(c.apply[0].type, static_cast<int>(T::Logs));
		TEST_ASSERT_EQUALS(c.apply[1].type, static_cast<int>(T::Rules));
		target.Processed(T::Logs);
		target.Processed(T::Rules);
		TEST_ASSERT_EQUALS(target.Floor(), 4u);

		// If a gap catch-up reads the Logs row before its live packet arrives, it still queues one run/receipt.
		hs::reload_gen::Tracker raced;
		raced.Boot(1);
		raced.Landed(1);
		TEST_ASSERT(raced.Accept(4, T::Rules)); // opens a gap before the Logs dispatch
		const auto catchup = raced.Plan({R(2, T::Opcodes), R(3, T::Logs), R(4, T::Rules)}, 4);
		TEST_ASSERT_EQUALS(catchup.apply.size(), 1u);
		TEST_ASSERT(catchup.apply[0].type == static_cast<int>(T::Logs));
		TEST_ASSERT(!raced.Accept(3, T::Logs)); // already queued by catch-up; the queued handler covers generation 3
		TEST_ASSERT(raced.Processed(T::Logs) == std::vector<uint64_t>{3});
	}

	// Review D5-8 #3: a reload for one zone server is numbered with its zone; the zone finds it after a move, the
	// others pass it over (their gap is no loss).
	void NamedTest()
	{
		namespace rg = hs::reload_gen;
		using T = ServerReload::Type;
		Row mine     = R(11, T::Quests);
		mine.zone    = "qeynos2";
		Row other    = R(12, T::Quests);
		other.zone   = "freport";
		Row instance = R(13, T::Quests);
		instance.zone     = "qeynos2";
		instance.instance = 7;
		TEST_ASSERT(rg::Mine(R(1, T::Quests), "qeynos2", 0));
		TEST_ASSERT(rg::Mine(mine, "qeynos2", 0));
		TEST_ASSERT(!rg::Mine(other, "qeynos2", 0));
		TEST_ASSERT(!rg::Mine(instance, "qeynos2", 0));
		TEST_ASSERT(rg::Lists("qeynos2,freport", "freport"));
		TEST_ASSERT(rg::Lists("qeynos2", "qeynos2"));
		TEST_ASSERT(!rg::Lists("qeynos2,freport", "qeynos"));
		TEST_ASSERT(!rg::Lists("", ""));

		hs::reload_gen::Tracker target;
		target.Boot(10);
		target.Landed(10);
		const auto c = target.Plan({mine, other, instance}, 13, "qeynos2", 0);
		TEST_ASSERT_EQUALS(c.apply.size(), 1u);
		TEST_ASSERT_EQUALS(c.apply[0].generation, 11u);
		TEST_ASSERT_EQUALS(c.others, 2u);
		TEST_ASSERT_EQUALS(c.missing, 0u);
		target.Processed(T::Quests);
		TEST_ASSERT_EQUALS(target.Floor(), 13u);

		// live: another zone's named reload is a gap here, which a catch-up closes without running anything
		hs::reload_gen::Tracker live;
		live.Boot(10);
		TEST_ASSERT(live.Accept(12, T::Rules));
		TEST_ASSERT(live.CatchUpDue());
		live.Processed(T::Rules);
		TEST_ASSERT_EQUALS(live.Floor(), 10u);
		Row named = R(11, T::Quests);
		named.zone = "freport";
		const auto d = live.Plan({named, R(12, T::Rules)}, 12, "qeynos2", 0);
		TEST_ASSERT(d.apply.empty());
		TEST_ASSERT_EQUALS(live.Floor(), 12u);
	}

	static std::string InvalidateBytes(uint16_t flags, uint64_t mask)
	{
		hs::content::invalidate::Invalidate in;
		in.flags       = flags;
		in.version     = 9;
		in.reload_mask = mask;
		in.npc_types   = {1001};
		std::string out;
		hs::content::invalidate::Encode(in, out);
		return out;
	}

	void InvalidateWireTest()
	{
		namespace rg  = hs::reload_gen;
		namespace inv = hs::content::invalidate;
		const auto body  = InvalidateBytes(inv::kFlagQuests | inv::kFlagRepop, 1ull << ServerReload::Type::Loot);
		const auto bytes = rg::EncodeInvalidate(77, body);
		rg::Numbered n;
		std::string  error;
		TEST_ASSERT_MSG(rg::Decode(bytes.data(), bytes.size(), n, error), error.c_str());
		TEST_ASSERT_EQUALS(n.generation, 77u);
		TEST_ASSERT_EQUALS(n.kind, rg::kContentInvalidate);
		TEST_ASSERT(n.invalidate == body);
		TEST_ASSERT_EQUALS(rg::KindName(rg::kContentInvalidate), std::string("Content Invalidation"));
		hs::reload_gen::Tracker t;
		t.Boot(76);
		TEST_ASSERT(t.Accept(77, rg::kContentInvalidate));
		t.Processed(ServerReload::Type::Loot); // a reload of a type the invalidation runs does not cover it
		TEST_ASSERT_EQUALS(t.Floor(), 76u);
		t.Processed(rg::kContentInvalidate); // RunInvalidate
		TEST_ASSERT_EQUALS(t.Floor(), 77u);
	}

	void InvalidateCatchUpTest()
	{
		namespace rg  = hs::reload_gen;
		namespace inv = hs::content::invalidate;
		using T       = ServerReload::Type;
		const uint64_t mask = (1ull << T::Loot) | (1ull << T::Doors) | (1ull << T::Traps);
		const auto     body = InvalidateBytes(inv::kFlagResetTimers, mask);

		inv::Invalidate out;
		std::string     error;
		// not held: all of it, the repop when the row's list names the zone
		TEST_ASSERT_MSG(rg::InvalidateForCatchUp(body, false, true, out, error), error.c_str());
		TEST_ASSERT(out.flags == (inv::kFlagResetTimers | inv::kFlagRepop));
		TEST_ASSERT_EQUALS(out.reload_mask, mask);
		TEST_ASSERT(out.npc_types == (std::set<uint32_t>{1001}));
		// held: the timer reset becomes a quests reload, no repop, the static data rebuild becomes its data, no traps
		TEST_ASSERT(rg::InvalidateForCatchUp(InvalidateBytes(inv::kFlagResetTimers | inv::kFlagRepop, mask), true,
			true, out, error));
		TEST_ASSERT_EQUALS(out.flags, inv::kFlagQuests);
		TEST_ASSERT_EQUALS(out.reload_mask, (1ull << T::Loot) | (1ull << T::AlternateCurrencies) |
			(1ull << T::NPCEmotes) | (1ull << T::VeteranRewards) | (1ull << T::ZonePoints));
		TEST_ASSERT(!rg::InvalidateForCatchUp("junk", false, false, out, error));

		// the catch-up: one invalidation the state holds, one it does not, one whose bytes are bad
		Row held = R(21, rg::kContentInvalidate);
		held.payload = body;
		held.repop_zones = "qeynos2";
		Row fresh = held;
		fresh.generation = 23;
		Row bad = R(22, rg::kContentInvalidate);
		bad.payload = "junk";
		hs::reload_gen::Tracker target;
		target.Boot(20);
		target.Landed(21);
		const auto c = target.Plan({held, bad, fresh}, 23, "qeynos2", 0);
		TEST_ASSERT_EQUALS(c.invalidate.size(), 2u);
		TEST_ASSERT(c.invalidate_held == (std::vector<bool>{true, false}));
		TEST_ASSERT_EQUALS(c.skipped, 1u);
		TEST_ASSERT_EQUALS(target.Floor(), 22u); // 23 runs with the next invalidation
		target.Processed(rg::kContentInvalidate);
		TEST_ASSERT_EQUALS(target.Floor(), 23u);
	}
};
