#pragma once

#include "common/hs_crash_ladder.h"
#include "common/zone_state/cold.h"
#include "common/hs_zone_effects.h"
#include "common/database/db_roles.h"
#include "cppunit/cpptest.h"

namespace crash_ladder_test {
using namespace hs::crash_ladder;
using nlohmann::json;

class CrashLadderTest : public Test::Suite {
public:
	CrashLadderTest()
	{
		TEST_ADD(CrashLadderTest::Attribution);
		TEST_ADD(CrashLadderTest::Watchdog);
		TEST_ADD(CrashLadderTest::Window);
		TEST_ADD(CrashLadderTest::Rollback);
		TEST_ADD(CrashLadderTest::FailedLoad);
		TEST_ADD(CrashLadderTest::IncidentSql);
		TEST_ADD(CrashLadderTest::EffectHorizon);
		TEST_ADD(CrashLadderTest::ColdCombat);
	}

private:
	const hs::crash_ladder::Zone key{4, 3};
	const json hosts = json::parse(R"([{"node":"a","process":"zonehost-1","host":"1","pid":41,
		"connected":false,"build":"abc","zones":[{"zone":"qeytoqrg","zone_id":4,"instance_id":0},
		{"zone":"qeytoqrg","zone_id":4,"instance_id":3},{"zone":"qeynos","zone_id":1,"instance_id":3}]}])");
	const json record = {{"pid",41},{"thread_kind","zone"},{"zone","qeytoqrg"},{"instance",3},{"reason","signal"}};
	const json event = {{"node","a"},{"name","zonehost-1"},{"pid",41},{"reason","crash"},{"by_zone",true},
	                    {"signal",11},{"breadcrumb",record.dump()},{"at",1234}};

	void Attribution()
	{
		auto f = Attribute(event, hosts);
		TEST_ASSERT(f && f->incident.zone == key && f->incident.kind == Kind::Crash);
		TEST_ASSERT(f->incident.host == "1" && f->build == "abc" && f->incident.at_ms == 1234000);
		auto e = event;
		auto r = record;
		e["reason"] = "exit";
		e["status"] = 1;
		e["signal"] = 0;
		r["signal"] = 11;
		e["breadcrumb"] = r.dump();
		f = Attribute(e, hosts);
		TEST_ASSERT(f && f->signal == 11);
		e["status"] = 0;
		TEST_ASSERT(!Attribute(e, hosts));
		e = event;
		for (const auto* thread : {"network", "db", "host", "unknown"}) {
			r["thread_kind"] = thread;
			e["breadcrumb"] = r.dump();
			TEST_ASSERT(!Attribute(e, hosts));
		}
		r["thread_kind"] = "job";
		e["breadcrumb"] = r.dump();
		TEST_ASSERT(Attribute(e, hosts).has_value());
		e["breadcrumb"] = "{";
		TEST_ASSERT(!Attribute(e, hosts));
		for (const auto* field : {"node", "pid", "name", "by_zone", "reason"}) {
			e = event;
			e.erase(field);
			TEST_ASSERT(!Attribute(e, hosts));
		}
		e = event;
		e["pid"] = 42;
		r["pid"] = 42;
		e["breadcrumb"] = r.dump();
		TEST_ASSERT(!Attribute(e, hosts)); // host entry belongs to a different incarnation
	}

	void EffectHorizon()
	{
		const uint64 first = 5000000, now = first + 1799999;
		const auto oldest = first - hs::zone_effects::kOldestFullMinutes * 60000ULL;
		const std::vector<Incident> rows = {{key,first,Kind::Crash}, {key,now,Kind::Stuck}};
		auto decide = [&](uint64 at) {
			return Decide(key, rows, {{4,at,"full"}}, now, 1800000, 120000, 9);
		};
		TEST_ASSERT(decide(oldest).rollback_seq == 4);
		TEST_ASSERT(decide(oldest - 1).skipped_rollback);
		TEST_ASSERT(now - oldest < hs::zone_effects::SweepKeepMinutes(30) * 60000ULL);
	}

	void ColdCombat()
	{
		namespace zs = hs::zone_state;
		zs::NpcCombatState state;
		state.hate[3] = {};
		auto& ai = state.ai[3];
		ai.combat_event = ai.primary_aggro = true;
		ai.cast.emplace();
		ai.timers[zs::kAiTimerSpellEnd] = {};
		ai.roambox_distance = 52;
		state.buffs[3] = {};
		zs::PrepareColdCombat(state);
		TEST_ASSERT(state.hate.empty() && !ai.cast && !ai.combat_event && !ai.primary_aggro);
		TEST_ASSERT(!ai.timers.count(zs::kAiTimerSpellEnd));
		TEST_ASSERT(state.buffs.count(3) && ai.roambox_distance == 52);
	}

	void Watchdog()
	{
		auto e = event;
		auto r = record;
		r["reason"] = "watchdog:db";
		e["breadcrumb"] = r.dump();
		TEST_ASSERT(!Attribute(e, hosts));
		r["reason"] = "watchdog:lua";
		e["breadcrumb"] = r.dump();
		auto f = Attribute(e, hosts);
		TEST_ASSERT(f && f->incident.kind == Kind::Stuck);
		e["breadcrumb"] = nullptr;
		e["tick_page"]["stuck"] = {{"zone","qeytoqrg"},{"zone_id",4},{"instance",3},{"phase","lua"}};
		TEST_ASSERT(!Attribute(e, hosts)); // only SIGKILL falls back to the tick page
		e["signal"] = 9;
		f = Attribute(e, hosts);
		TEST_ASSERT(f && f->incident.zone == key && f->incident.kind == Kind::Stuck);
		e["tick_page"]["stuck"]["phase"] = "db";
		TEST_ASSERT(!Attribute(e, hosts));
	}

	void Window()
	{
		std::vector<Incident> rows = {{{4,0},1000,Kind::Crash}, {{5,3},1000,Kind::Crash},
			{key,500,Kind::Crash}, {key,1501,Kind::Crash}, {key,800,Kind::Takeover,4}};
		auto decide = [&] { return Decide(key, rows, {}, 1500, 1000, 120, 5); };
		auto d = decide();
		TEST_ASSERT(!d.failures && !d.isolate && d.load == Load::Latest);
		rows.push_back({key,501,Kind::Stuck});
		d = decide();
		TEST_ASSERT(d.failures == 1 && d.isolate && d.load == Load::Latest);
		rows.push_back({key,1100,Kind::Crash});
		d = decide();
		TEST_ASSERT(d.failures == 2 && d.skipped_rollback && d.load == Load::Fresh && d.isolate);
		rows.push_back({key,1200,Kind::Crash});
		d = decide();
		TEST_ASSERT(d.load == Load::Fresh && d.quarantine == Quarantine::All && !d.skipped_rollback);
		rows.push_back({key,1300,Kind::Crash});
		d = decide();
		TEST_ASSERT(d.failures == 4 && d.load == Load::Down && !d.isolate);
	}

	void Rollback()
	{
		std::vector<Incident> rows = {{key,1300,Kind::Stuck}, {key,1000,Kind::Crash}, {key,1020,Kind::Takeover,9}};
		std::vector<hs::zone_state::KeptFull> files = {{4,879,"a"}, {9,880,"used"}, {5,880,"b"},
			{6,881,"too new"}, {12,1400,"future"}, {7,880,"latest"}};
		auto decide = [&] { return Decide(key, rows, files, 1300, 1000, 120, 7); };
		auto d = decide();
		TEST_ASSERT(d.load == Load::Rollback && d.rollback_seq == 5 && d.quarantine == Quarantine::Latest);
		rows.push_back({key,1300,Kind::Rollback,5});
		TEST_ASSERT(decide().rollback_seq == 4);
		rows.push_back({key,1300,Kind::Rollback,4});
		TEST_ASSERT(decide().skipped_rollback);
	}

	void FailedLoad()
	{
		const std::vector<Incident> rows = {{key,100,Kind::LoadFailed,7}};
		auto d = Decide(key, rows, {{7,1,"bad"}}, 100, 1000, 120, 7);
		TEST_ASSERT(d.failures == 1 && d.isolate && d.load == Load::Fresh && d.skipped_rollback);
		std::vector<Incident> both{{key, 1000, Kind::Crash, 0, "1"}, {key, 2000, Kind::LoadFailed, 7, "iso2"},
			{key, 2000, Kind::Crash, 0, "iso2"}};
		auto paired = Decide(key, both, {{7, 1, "bad"}, {6, 2, "older"}}, 2000, 3000, 120, 8);
		TEST_ASSERT(paired.failures == 2 && paired.rollback_seq == 6);
		both.back().host = "other";
		TEST_ASSERT(Decide(key, both, {}, 2000, 3000, 120, 8).failures == 3);
	}

	void IncidentSql()
	{
		auto f = Attribute(event, hosts);
		TEST_ASSERT(f.has_value());
		const auto sql = InsertSql(*f, [](const std::string& s) { return s; });
		TEST_ASSERT(sql.find("'crash',11,'zone','abc','signal'") != std::string::npos);
		hs::db::Configure("", "peq_logs");
		std::string out;
		const bool routed = hs::db::QualifyTables(sql, out);
		hs::db::Configure("", "");
		TEST_ASSERT(routed && out.starts_with("INSERT INTO `peq_logs`.`hs_zone_incidents`"));
	}
};
} // namespace crash_ladder_test
