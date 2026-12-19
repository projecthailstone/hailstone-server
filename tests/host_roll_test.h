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

// Release-aware hosts and the drain-based rolling restart (docs/server/zone-hosts.md H5-8): hs-control's HostRoll
// with stand-in I/O (the plan and its refusals, the T host's name and hs-node entry, the pairwise steps: start on a
// free block, hello, drain, planned moves with the quietest zone first and at most parallel_moves at a time, a zone
// left to the drain deadline after two failed moves, empty, stop, the next pair on the freed block; the failures and
// the abort undraining an R host that still holds zones), the preferred release in hs-control's placement push and in
// world's host choice, the host hello's release, and the zone host's --like.

#include "common/hs_host_protocol.h"
#include "common/hs_placement.h"
#include "common/json/json.h"
#include "common/json/json.hpp"
#include "cppunit/cpptest.h"
#include "hs-control/cluster.h"
#include "hs-control/host_roll.h"
#include "hs-node/node_core.h"
#include "zone/zone_host.h"

#include "fmt/format.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

class HostRollTest : public Test::Suite {
public:
	HostRollTest()
	{
		TEST_ADD(HostRollTest::NamesTest);
		TEST_ADD(HostRollTest::OptionsTest);
		TEST_ADD(HostRollTest::PlanTest);
		TEST_ADD(HostRollTest::RollTest);
		TEST_ADD(HostRollTest::MoveFailureTest);
		TEST_ADD(HostRollTest::DeadlinePassedTest);
		TEST_ADD(HostRollTest::HelloTimeoutTest);
		TEST_ADD(HostRollTest::NoBlockTest);
		TEST_ADD(HostRollTest::AbortTest);
		TEST_ADD(HostRollTest::TGoneTest);
		TEST_ADD(HostRollTest::PreferTest);
		TEST_ADD(HostRollTest::HelloReleaseTest);
		TEST_ADD(HostRollTest::LikeTest);
		TEST_ADD(HostRollTest::HoldTest);
		TEST_ADD(HostRollTest::PreferRestoredTest);
		TEST_ADD(HostRollTest::RecoverTest);
		TEST_ADD(HostRollTest::BackoffTest);
		TEST_ADD(HostRollTest::PauseTest);
		TEST_ADD(HostRollTest::AbortEmptyTest);
		TEST_ADD(HostRollTest::AdoptTest);
		TEST_ADD(HostRollTest::UnansweredDrainTest);
		TEST_ADD(HostRollTest::LongNameTest);
	}

private:
	using json = nlohmann::json;
	using Roll = hs::control::HostRoll;

	static constexpr const char* kRelR = "1111111111111111111111111111111111111111";
	static constexpr const char* kRelT = "abc1234def5678901234567890123456789abcde";

	struct Rig {
		json                                     hosts = json::array();
		json                                     nodes = json::array();
		std::deque<std::function<void()>>        pending; // the Io's answers, given by the test
		std::vector<std::pair<std::string, json>> starts;
		std::vector<std::pair<std::string, uint32_t>> drains;
		std::vector<std::string>                 undrains;
		std::vector<std::string>                 stops;
		std::vector<std::string>                 moves; // "zone@inst->target"
		std::vector<std::string>                 prefers;
		std::vector<std::map<std::string, uint32_t>> holds;
		std::vector<json>                        saves;
		bool                                     undrain_ok = true;
		std::vector<std::string>                 audits; // "action target result"
		std::vector<std::string>                 logs;
		// what the next answers say
		bool                                     start_ok = true, drain_ok = true, stop_ok = true;
		std::map<std::string, int>               move_fail;   // zone -> failures left
		std::map<std::string, int>               move_refuse; // zone -> plan-time refusals left (not sent)
		std::vector<std::function<void(Roll::MoveResult)>> move_done;
		Roll                                     roll;

		Rig() : roll(Io()) {}

		Roll::Io Io()
		{
			Roll::Io io;
			io.hosts = [this] { return hosts; };
			io.nodes = [this] { return nodes; };
			io.start = [this](const std::string& node, json spec, Roll::Done done) {
				starts.emplace_back(node, spec);
				pending.push_back([this, done] { done(start_ok, start_ok ? "" : "no binary"); });
			};
			io.drain = [this](const std::string& h, uint32_t d, Roll::Done done) {
				drains.emplace_back(h, d);
				pending.push_back([this, done] { done(drain_ok, drain_ok ? "" : "refused"); });
			};
			io.undrain = [this](const std::string& h, Roll::Done done) {
				undrains.push_back(h);
				done(undrain_ok, undrain_ok ? "" : "not answered");
			};
			io.move = [this](const std::string& zone, uint32_t inst, const std::string& target, const std::string&,
			                 std::function<void(Roll::MoveResult)> done) {
				moves.push_back(fmt::format("{}@{}->{}", zone, inst, target));
				move_done.push_back(done);
			};
			io.stop = [this](const std::string& h, Roll::Done done) {
				stops.push_back(h);
				pending.push_back([this, done] { done(stop_ok, stop_ok ? "" : "refused"); });
			};
			io.prefer = [this](const std::string& r) { prefers.push_back(r); };
			io.hold   = [this](const std::map<std::string, uint32_t>& h) { holds.push_back(h); };
			io.save   = [this](const json& st) { saves.push_back(st); };
			io.log    = [this](bool, const std::string& l) { logs.push_back(l); };
			return io;
		}

		Roll::AuditFn Audit()
		{
			return [this](const std::string& a, const std::string& t, const std::string& r, const std::string&) {
				audits.push_back(a + " " + t + " " + r);
			};
		}

		void Answer()
		{
			while (!pending.empty()) {
				auto f = std::move(pending.front());
				pending.pop_front();
				f();
			}
		}

		// The move answers in order; a zone in move_fail fails while its count lasts, else it moves: the zone leaves
		// `from` and runs on `to`
		void AnswerMoves(const std::string& from)
		{
			auto dones = std::move(move_done);
			move_done.clear();
			size_t first = moves.size() - dones.size();
			for (size_t i = 0; i < dones.size(); ++i) {
				const auto m    = moves[first + i];
				const auto zone = m.substr(0, m.find('@'));
				const auto to   = m.substr(m.find("->") + 2);
				Roll::MoveResult res;
				if (move_fail[zone] > 0) {
					--move_fail[zone];
					res.reason = "the target refused the state";
				}
				else if (move_refuse[zone] > 0) {
					--move_refuse[zone];
					res.sent   = false;
					res.reason = "the target host runs the zone already";
				}
				else {
					res.ok   = true;
					res.body = json{{"freeze_ms", 120}};
					MoveZone(zone, from, to);
				}
				dones[i](res);
			}
		}

		json* Host(const std::string& name)
		{
			for (auto& h : hosts) {
				if (h["host"] == name) {
					return &h;
				}
			}
			return nullptr;
		}

		void AddHost(const std::string& name, const std::string& release, json zones, bool isolation = false,
		             bool node = true)
		{
			hosts.push_back(json{{"host", name}, {"process", node ? "zonehost-" + name : ""}, {"node", node ? "hst" : ""},
			                     {"connected", true}, {"accepting", true}, {"isolation", isolation},
			                     {"release", release}, {"zones", std::move(zones)}});
		}

		void MoveZone(const std::string& zone, const std::string& from, const std::string& to)
		{
			auto* f = Host(from);
			auto* t = Host(to);
			json  kept = json::array();
			for (auto& z : (*f)["zones"]) {
				if (z["zone"] == zone) {
					if (t) {
						(*t)["zones"].push_back(z);
					}
				}
				else {
					kept.push_back(z);
				}
			}
			(*f)["zones"] = kept;
		}

		void SetFree(int free)
		{
			nodes = json::array({json{{"node", "hst"}, {"connected", true}, {"releases", json::array({kRelR, kRelT})},
			                          {"port_pool", json{{"free", free}}}}});
		}

		static json Z(const std::string& zone, uint32_t players, const std::string& state = "running")
		{
			return json{{"zone", zone}, {"zone_id", 1}, {"instance_id", 0}, {"players", players}, {"state", state}};
		}

		bool Has(const std::vector<std::string>& v, const std::string& s) const
		{
			return std::find(v.begin(), v.end(), s) != v.end();
		}
	};

	static Roll::Options Opt(const std::string& release = "abc1234", std::vector<std::string> hosts = {})
	{
		Roll::Options o;
		o.release = release;
		o.hosts   = std::move(hosts);
		return o;
	}

	void NamesTest()
	{
		TEST_ASSERT_EQUALS(Roll::BaseOf("1"), std::string("1"));
		TEST_ASSERT_EQUALS(Roll::BaseOf("1-abc1234"), std::string("1"));
		TEST_ASSERT_EQUALS(Roll::BaseOf("1-abcdefg"), std::string("1-abcdefg")); // g is not hex
		TEST_ASSERT_EQUALS(Roll::THostName("1", kRelT), std::string("1-abc1234"));
		TEST_ASSERT_EQUALS(Roll::THostName("1-abc1234", kRelR), std::string("1-1111111")); // no growing names
		const auto dev = Roll::THostName("1-abc1234", std::string(kRelT) + "-dev-20261217T140000Z");
		TEST_ASSERT(dev != "1-abc1234");
		TEST_ASSERT_EQUALS(Roll::BaseOf(dev), std::string("1"));
		TEST_ASSERT(dev != Roll::THostName("1-abc1234", std::string(kRelT) + "-dev-20261217T150000Z"));
		const auto long_name = Roll::THostName("a-very-long-zone-host-name", kRelT);
		TEST_ASSERT_EQUALS(long_name.size(), size_t{24});
		TEST_ASSERT(hs::zonehost::ValidHostName(long_name));
		TEST_ASSERT_EQUALS(long_name.substr(16), std::string("-abc1234"));

		// the entry hs-node takes over its link (a release's binary only) and the host's own arguments
		const auto spec = Roll::TSpec("1-abc1234", "1", kRelT);
		hs::node::ProcessSpec ps;
		std::string           error;
		TEST_ASSERT(hs::node::ParseLinkSpec(spec, ps, error));
		TEST_ASSERT_EQUALS(ps.name, std::string("zonehost-1-abc1234"));
		TEST_ASSERT_EQUALS(ps.bin, std::string("zonehost"));
		TEST_ASSERT_EQUALS(ps.release, std::string(kRelT));
		TEST_ASSERT_EQUALS(ps.kind, std::string("zonehost"));
		TEST_ASSERT_EQUALS(ps.ports, std::string("spare"));
		TEST_ASSERT(ps.watchdog);
		std::vector<std::string> args{"zonehost"};
		for (const auto& a : ps.args) {
			args.push_back(a == "{ports}" ? "7075-7099" : a);
		}
		std::vector<char*> argv;
		for (auto& a : args) {
			argv.push_back(a.data());
		}
		hs::zonehost::Options ho;
		TEST_ASSERT(hs::zonehost::ParseOptions(static_cast<int>(argv.size()), argv.data(), ho, &error));
		TEST_ASSERT_EQUALS(ho.host, std::string("1-abc1234"));
		TEST_ASSERT_EQUALS(ho.like, std::string("1"));
		TEST_ASSERT_EQUALS(ho.SettingsKey(), std::string("1"));
		TEST_ASSERT_EQUALS(ho.port_low, uint16_t{7075});
	}

	void OptionsTest()
	{
		Roll::Options o;
		std::string   error;
		TEST_ASSERT(Roll::ParseOptions(json{{"release", "abc1234"}}, o, error));
		TEST_ASSERT_EQUALS(o.deadline_s, Roll::kDefaultDeadlineS);
		TEST_ASSERT_EQUALS(o.parallel_moves, Roll::kDefaultParallelMoves);
		TEST_ASSERT_EQUALS(o.mode, std::string("shadow"));
		TEST_ASSERT(Roll::ParseOptions(json{{"release", kRelT}, {"hosts", json::array({"1", "zonehost-2"})}, {"deadline_s", 300},
		                                    {"parallel_moves", 1}, {"mode", "bytes"}, {"start_timeout_s", 60}}, o, error));
		TEST_ASSERT_EQUALS(o.hosts.size(), size_t{2});
		TEST_ASSERT_EQUALS(o.deadline_s, uint32_t{300});
		TEST_ASSERT_EQUALS(o.mode, std::string("bytes"));
		TEST_ASSERT(!Roll::ParseOptions(json::object(), o, error));                           // no release
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "abc12"}}, o, error));               // too short
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "../../x1234"}}, o, error));         // not a name
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "abc1234"}, {"deadline_s", 5}}, o, error));
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "abc1234"}, {"parallel_moves", 0}}, o, error));
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "abc1234"}, {"mode", "fast"}}, o, error));
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "abc1234"}, {"hosts", json::array({"1", "1"})}}, o, error));
		TEST_ASSERT(!Roll::ParseOptions(json{{"release", "abc1234"}, {"hosts", "1"}}, o, error));
	}

	void PlanTest()
	{
		Rig r;
		r.SetFree(2);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 3)}));
		r.AddHost("2", "", json::array({Rig::Z("freporte", 0)}));
		r.AddHost("3", "", json::array(), true);           // an isolation host
		r.AddHost("h", "", json::array(), false, false);   // started by hand
		int         status = 0;
		std::string error;
		// the release: by name or prefix, on a connected node
		TEST_ASSERT(!r.roll.Start(Opt("fffffff"), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT_EQUALS(status, 404);
		r.nodes[0]["releases"].push_back("abc1234ffffffffffffffffffffffffffffffff0");
		TEST_ASSERT(!r.roll.Start(Opt("abc1234"), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT_EQUALS(status, 409); // two releases start so
		// the hosts named
		TEST_ASSERT(!r.roll.Start(Opt(kRelT, {"9"}), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT_EQUALS(status, 404);
		TEST_ASSERT(!r.roll.Start(Opt(kRelT, {"3"}), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT(error.find("isolation host") != std::string::npos);
		TEST_ASSERT(!r.roll.Start(Opt(kRelT, {"h"}), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT(error.find("hs-node") != std::string::npos);
		TEST_ASSERT(!r.roll.Start(Opt(kRelT, {"1", "zonehost-1"}), "gm", r.Audit(), 1000, status, error));
		(*r.Host("2"))["release"] = kRelT;
		TEST_ASSERT(!r.roll.Start(Opt(kRelT, {"2"}), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT(error.find("already runs") != std::string::npos);
		// the new host's name is taken by a connected host on another release (one on T is adopted: AdoptTest)
		r.AddHost("1-abc1234", kRelR, json::array());
		TEST_ASSERT(!r.roll.Start(Opt(kRelT, {"1"}), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT(error.find("connected already") != std::string::npos);
		r.hosts.erase(r.hosts.end() - 1);
		// every eligible host on T already: nothing to roll
		(*r.Host("1"))["release"] = kRelT;
		TEST_ASSERT(!r.roll.Start(Opt(kRelT), "gm", r.Audit(), 1000, status, error));
		TEST_ASSERT(error.find("nothing to roll") != std::string::npos);
		TEST_ASSERT(r.starts.empty() && r.audits.empty() && r.prefers.empty());

		// the default list: the quietest host first, isolation and hand-started hosts left out
		Rig q;
		q.SetFree(1);
		q.AddHost("1", "", json::array({Rig::Z("qeynos2", 3)}));
		q.AddHost("2", "", json::array({Rig::Z("freporte", 0), Rig::Z("soldungb", 1)}));
		q.AddHost("3", "", json::array(), true);
		TEST_ASSERT(q.roll.Start(Opt("abc1234"), "gm", q.Audit(), 1000, status, error));
		const auto j = q.roll.Json(1000);
		TEST_ASSERT_EQUALS(j["pairs"].size(), size_t{2});
		TEST_ASSERT_EQUALS(j["pairs"][0]["r_host"], json("2"));
		TEST_ASSERT_EQUALS(j["pairs"][0]["t_host"], json("2-abc1234"));
		TEST_ASSERT_EQUALS(j["pairs"][1]["r_host"], json("1"));
		TEST_ASSERT_EQUALS(j["release"], json(kRelT));
		TEST_ASSERT(q.Has(q.prefers, kRelT));
		TEST_ASSERT(q.Has(q.audits, std::string("host.roll ") + kRelT + " ok"));
		// one at a time
		TEST_ASSERT(!q.roll.Start(Opt("abc1234"), "gm", q.Audit(), 1000, status, error));
		TEST_ASSERT_EQUALS(status, 409);
	}

	// Two hosts rolled one after the other: the second T host takes the block the first R host gave back
	void RollTest()
	{
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 2), Rig::Z("freporte", 0), Rig::Z("soldungb", 1)}));
		r.AddHost("2", "", json::array({Rig::Z("qcat", 0)}));
		int         status = 0;
		std::string error;
		auto        o = Opt(kRelT, {"1", "2"});
		o.deadline_s  = 600;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 1000, status, error));
		// start: the entry on hst
		TEST_ASSERT_EQUALS(r.starts.size(), size_t{1});
		TEST_ASSERT_EQUALS(r.starts[0].first, std::string("hst"));
		TEST_ASSERT_EQUALS(r.starts[0].second["name"], json("zonehost-1-abc1234"));
		r.Answer();
		r.roll.Tick(2000);
		TEST_ASSERT_EQUALS(r.roll.Json(2000)["pairs"][0]["phase"], json("hello"));
		TEST_ASSERT(r.drains.empty()); // nothing drained before T is up
		r.SetFree(0);
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(3000);
		TEST_ASSERT_EQUALS(r.drains.size(), size_t{1});
		TEST_ASSERT_EQUALS(r.drains[0].first, std::string("1"));
		TEST_ASSERT_EQUALS(r.drains[0].second, uint32_t{600});
		r.Answer();
		r.roll.Tick(4000);
		// two moves at a time, the quietest first
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{2});
		TEST_ASSERT_EQUALS(r.moves[0], std::string("freporte@0->1-abc1234"));
		TEST_ASSERT_EQUALS(r.moves[1], std::string("soldungb@0->1-abc1234"));
		r.roll.Tick(5000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{2}); // none more while two are in flight
		r.AnswerMoves("1");
		r.roll.Tick(6000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{3});
		TEST_ASSERT_EQUALS(r.moves[2], std::string("qeynos2@0->1-abc1234"));
		r.AnswerMoves("1");
		r.roll.Tick(7000);
		// empty: R stops
		TEST_ASSERT_EQUALS(r.stops.size(), size_t{1});
		TEST_ASSERT_EQUALS(r.stops[0], std::string("1"));
		r.hosts.erase(r.hosts.begin()); // host 1 gone, its block free again
		r.SetFree(1);
		r.Answer();
		r.roll.Tick(8000);
		auto j = r.roll.Json(8000);
		TEST_ASSERT_EQUALS(j["pairs"][0]["phase"], json("done"));
		TEST_ASSERT_EQUALS(j["pairs"][0]["moved"], json(3));
		TEST_ASSERT_EQUALS(j["pairs"][1]["phase"], json("start"));
		TEST_ASSERT_EQUALS(r.starts.size(), size_t{2});
		TEST_ASSERT_EQUALS(r.starts[1].second["name"], json("zonehost-2-abc1234"));
		r.Answer();
		r.AddHost("2-abc1234", kRelT, json::array());
		r.roll.Tick(9000);
		r.Answer();
		r.roll.Tick(10000);
		TEST_ASSERT_EQUALS(r.moves.back(), std::string("qcat@0->2-abc1234"));
		r.AnswerMoves("2");
		r.roll.Tick(11000);
		r.Answer();
		r.roll.Tick(12000);
		j = r.roll.Json(12000);
		TEST_ASSERT_EQUALS(j["state"], json("done"));
		TEST_ASSERT_EQUALS(j["pairs"][1]["phase"], json("done"));
		TEST_ASSERT(r.undrains.empty());
		TEST_ASSERT(!r.roll.Running());
		size_t moved_audits = std::count_if(r.audits.begin(), r.audits.end(), [](const std::string& a) {
			return a.rfind("zone.move ", 0) == 0 && a.find(" ok") != std::string::npos;
		});
		TEST_ASSERT_EQUALS(moved_audits, size_t{4});
		TEST_ASSERT_EQUALS(r.audits.back(), std::string("host.roll ") + kRelT + " ok");
		// the zones are on the new hosts
		TEST_ASSERT_EQUALS((*r.Host("1-abc1234"))["zones"].size(), size_t{3});
		TEST_ASSERT_EQUALS((*r.Host("2-abc1234"))["zones"].size(), size_t{1});
	}

	// cold_ok: a zone whose move fails twice is left to R's drain deadline; R stops once the host stopped it there
	void MoveFailureTest()
	{
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		int         status = 0;
		std::string error;
		auto        o = Opt(kRelT);
		o.deadline_s  = 120;
		o.cold_ok     = true;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.move_fail["qeynos2"] = 2;
		r.roll.Tick(2000);
		r.AnswerMoves("1");
		r.roll.Tick(13000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{2}); // tried again after the back-off
		r.AnswerMoves("1");
		r.roll.Tick(24000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{2}); // no third try
		auto j = r.roll.Json(24000);
		TEST_ASSERT_EQUALS(j["pairs"][0]["phase"], json("empty"));
		TEST_ASSERT_EQUALS(j["pairs"][0]["left"], json(1));
		TEST_ASSERT(r.stops.empty()); // the zone is still there
		// the host's deadline stops it (players saved and kicked): then R stops
		(*r.Host("1"))["zones"] = json::array();
		r.roll.Tick(122000);
		TEST_ASSERT_EQUALS(r.stops.size(), size_t{1});
		r.Answer();
		r.roll.Tick(123000);
		TEST_ASSERT_EQUALS(r.roll.Json(123000)["state"], json("done"));
		const auto failed = std::count_if(r.audits.begin(), r.audits.end(), [](const std::string& a) {
			return a == "zone.move qeynos2 failed"; // as POST zones/qeynos2/0/move audits it
		});
		TEST_ASSERT_EQUALS(failed, 2);
	}

	// Without cold_ok the pair stops short of R's deadline with a zone not moved: the roll fails and R is undrained
	// before the deadline kicks anyone. With cold_ok: past the deadline and the grace
	void DeadlinePassedTest()
	{
		{
			Rig r;
			r.SetFree(1);
			r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
			int         status = 0;
			std::string error;
			auto        o = Opt(kRelT);
			o.deadline_s  = 60;
			TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
			r.Answer();
			r.AddHost("1-abc1234", kRelT, json::array());
			r.roll.Tick(1000);
			r.Answer();
			r.roll.Tick(2000);
			TEST_ASSERT_EQUALS(r.moves.size(), size_t{1}); // in flight, never answered
			r.roll.Tick(1000 + 60000 - 16000);
			TEST_ASSERT(r.roll.Running());
			r.roll.Tick(1000 + 60000 - 15000); // a quarter of 60 s before it
			const auto j = r.roll.Json(0);
			TEST_ASSERT_EQUALS(j["state"], json("failed"));
			TEST_ASSERT(j["message"].get<std::string>().find("before its drain deadline") != std::string::npos);
			TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1});
		}
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		int         status = 0;
		std::string error;
		auto        o = Opt(kRelT);
		o.deadline_s  = 60;
		o.cold_ok     = true;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.roll.Tick(2000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{1}); // in flight, never answered
		r.roll.Tick(1000 + 60000 + Roll::kEmptyGraceS * 1000 + 1000);
		const auto j = r.roll.Json(0);
		TEST_ASSERT_EQUALS(j["state"], json("failed"));
		TEST_ASSERT(j["message"].get<std::string>().find("past its drain deadline") != std::string::npos);
		TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1});
		// a late answer of the move is dropped
		r.AnswerMoves("1");
		TEST_ASSERT_EQUALS(r.roll.Json(0)["pairs"][0]["moved"], json(0));
	}

	void HelloTimeoutTest()
	{
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		int         status = 0;
		std::string error;
		auto        o     = Opt(kRelT);
		o.start_timeout_s = 30;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.roll.Tick(10000);
		TEST_ASSERT(r.roll.Running());
		r.roll.Tick(31000);
		TEST_ASSERT_EQUALS(r.roll.Json(31000)["state"], json("failed"));
		TEST_ASSERT(r.drains.empty() && r.undrains.empty() && r.stops.empty());
		TEST_ASSERT_EQUALS(r.audits.back(), std::string("host.roll ") + kRelT + " failed");

		// a refused start fails at once
		Rig s;
		s.SetFree(1);
		s.AddHost("1", "", json::array());
		s.start_ok = false;
		TEST_ASSERT(s.roll.Start(Opt(kRelT), "gm", s.Audit(), 0, status, error));
		s.Answer();
		TEST_ASSERT_EQUALS(s.roll.Json(0)["state"], json("failed"));
		TEST_ASSERT(s.roll.Json(0)["message"].get<std::string>().find("no binary") != std::string::npos);
	}

	void NoBlockTest()
	{
		Rig r;
		r.SetFree(0);
		r.AddHost("1", "", json::array());
		int         status = 0;
		std::string error;
		auto        o     = Opt(kRelT);
		o.start_timeout_s = 30;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		TEST_ASSERT(r.starts.empty()); // waits for a block
		r.roll.Tick(5000);
		TEST_ASSERT(r.starts.empty());
		r.SetFree(1);
		r.roll.Tick(6000);
		TEST_ASSERT_EQUALS(r.starts.size(), size_t{1});

		Rig s;
		s.SetFree(0);
		s.AddHost("1", "", json::array());
		TEST_ASSERT(s.roll.Start(o, "gm", s.Audit(), 0, status, error));
		s.roll.Tick(31000);
		TEST_ASSERT_EQUALS(s.roll.Json(0)["state"], json("failed"));
		TEST_ASSERT(s.roll.Json(0)["message"].get<std::string>().find("no free port block") != std::string::npos);
	}

	void AbortTest()
	{
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1), Rig::Z("freporte", 0), Rig::Z("qcat", 2)}));
		r.AddHost("2", "", json::array({Rig::Z("soldungb", 0)}));
		int         status = 0;
		std::string error;
		auto        o     = Opt(kRelT, {"1", "2"});
		o.parallel_moves  = 1;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.roll.Tick(2000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{1});
		TEST_ASSERT(r.roll.Abort("admin", 2500, error));
		TEST_ASSERT_EQUALS(r.roll.Json(2500)["state"], json("aborting"));
		TEST_ASSERT(r.roll.Running());
		r.AnswerMoves("1"); // the move in flight ends
		r.roll.Tick(3000);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{1}); // no new move
		const auto j = r.roll.Json(3000);
		TEST_ASSERT_EQUALS(j["state"], json("aborted"));
		TEST_ASSERT_EQUALS(j["pairs"][0]["moved"], json(1));
		TEST_ASSERT_EQUALS(j["pairs"][1]["phase"], json("pending")); // the second pair never started
		TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1});            // R keeps its other zones, undrained
		TEST_ASSERT_EQUALS(r.undrains[0], std::string("1"));
		TEST_ASSERT(r.stops.empty());
		TEST_ASSERT(r.Has(r.audits, std::string("host.roll.abort ") + kRelT + " ok"));
		TEST_ASSERT(!r.roll.Abort("admin", 4000, error)); // nothing running

		// an abort before the drain: nothing to undrain
		Rig s;
		s.SetFree(1);
		s.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		TEST_ASSERT(s.roll.Start(Opt(kRelT), "gm", s.Audit(), 0, status, error));
		s.Answer();
		TEST_ASSERT(s.roll.Abort("admin", 100, error));
		TEST_ASSERT_EQUALS(s.roll.Json(100)["state"], json("aborted"));
		TEST_ASSERT(s.drains.empty() && s.undrains.empty());
	}

	void TGoneTest()
	{
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1), Rig::Z("qcat", 1)}));
		int         status = 0;
		std::string error;
		TEST_ASSERT(r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.roll.Tick(2000);
		(*r.Host("1-abc1234"))["connected"] = false;
		r.roll.Tick(3000);
		TEST_ASSERT_EQUALS(r.roll.Json(3000)["state"], json("failed"));
		TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1});
		// a refused (or unanswered) drain fails the roll; R is undrained all the same (it may have taken the drain)
		Rig s;
		s.SetFree(1);
		s.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		s.drain_ok = false;
		TEST_ASSERT(s.roll.Start(Opt(kRelT), "gm", s.Audit(), 0, status, error));
		s.Answer();
		s.AddHost("1-abc1234", kRelT, json::array());
		s.roll.Tick(1000);
		s.Answer();
		TEST_ASSERT_EQUALS(s.roll.Json(1000)["state"], json("failed"));
		TEST_ASSERT(s.moves.empty());
		TEST_ASSERT_EQUALS(s.undrains.size(), size_t{1});
	}

	// hs-control's push names the hosts of the preferred release; world's host choice takes them first
	void PreferTest()
	{
		hs::placement::Push p;
		p.prefer = {"1-abc1234"};
		hs::placement::Push back;
		std::string         error;
		TEST_ASSERT(hs::placement::ParsePush(hs::placement::PushJson(p), back, error));
		TEST_ASSERT_EQUALS(back.prefer.size(), size_t{1});
		TEST_ASSERT_EQUALS(back.prefer[0], std::string("1-abc1234"));
		TEST_ASSERT(hs::placement::ParsePush(json{{"zones", json::array()}}, back, error)); // a push before H5-8
		TEST_ASSERT(back.prefer.empty());
		TEST_ASSERT(!hs::placement::ParsePush(json{{"prefer", "x"}}, back, error));

		// world: the preferred host even when it is busier; without one, the lowest load
		hs::hosts::HostList l;
		auto                a = HelloOf("a");
		auto                b = HelloOf("b");
		hs::hosts::HostZone z;
		z.zone    = "qeynos";
		z.zone_id = 1;
		z.state   = "running";
		b.zones.push_back(z);
		l.Hello(1, a, 0);
		l.Hello(2, b, 0);
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("a"));
		l.SetPreferredHosts({"b"});
		TEST_ASSERT(l.IsPreferred(*l.Find("b")));
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("b"));
		TEST_ASSERT_EQUALS(l.Choose("a")->hello.host, std::string("a")); // a zone's primary still wins
		l.SetAccepting(2, false);                                         // a preferred host that cannot take it
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("a"));
		l.SetPreferredHosts({});
		l.SetAccepting(2, true);
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("a"));

		// hs-control: the connected hosts whose hello names the release, pushed at once and at their hello
		std::vector<json> pushes;
		json              hosts = json::array();
		hs::control::Cluster::Io io;
		io.hosts = [&hosts] { return hosts; };
		io.world = [&pushes](json body, hs::control::Cluster::Done) { pushes.push_back(std::move(body)); };
		io.db    = [](std::vector<hs::control::Cluster::Sql>) {};
		io.load  = [](std::function<void(std::vector<hs::placement::Placement>, bool)> done) { done({}, true); };
		hs::control::Cluster c(io, {});
		hosts.push_back(json{{"host", "1"}, {"connected", true}, {"accepting", true}, {"release", ""}, {"zones", json::array()}});
		c.Load(100);
		pushes.clear();
		c.SetPreferredRelease(kRelT, 100);
		TEST_ASSERT_EQUALS(pushes.size(), size_t{1});
		TEST_ASSERT(pushes.back()["prefer"].empty());
		hosts.push_back(json{{"host", "1-abc1234"}, {"connected", true}, {"accepting", true}, {"release", kRelT},
		                     {"zones", json::array()}});
		c.OnHostEvent(json{{"op", "host.hello"}, {"host", "1-abc1234"}}, 101);
		TEST_ASSERT_EQUALS(pushes.back()["prefer"], json::array({"1-abc1234"}));
		TEST_ASSERT_EQUALS(c.Json(101)["preferred_release"], json(kRelT));
		TEST_ASSERT_EQUALS(c.Json(101)["hosts"].size(), size_t{2});
		pushes.clear();
		c.SetPreferredRelease(kRelT, 102); // unchanged: no push
		TEST_ASSERT(pushes.empty());
	}

	void HelloReleaseTest()
	{
		hs::hosts::HostHello h = HelloOf("1-abc1234");
		h.release              = kRelT;
		hs::hosts::HostHello back;
		std::string          error;
		TEST_ASSERT(hs::hosts::ParseHello(hs::hosts::HelloJson(h), back, error));
		TEST_ASSERT_EQUALS(back.release, std::string(kRelT));
		auto j = hs::hosts::HelloJson(HelloOf("1"));
		j.erase("release"); // a host before H5-8
		TEST_ASSERT(hs::hosts::ParseHello(j, back, error));
		TEST_ASSERT(back.release.empty());
		j["release"] = 5;
		TEST_ASSERT(!hs::hosts::ParseHello(j, back, error));
	}

	// zonehost --like: the settings of another host's entry (a T host takes its R host's address)
	void LikeTest()
	{
		Json::Value defaults(Json::objectValue), hosts(Json::objectValue);
		hosts["1"]["address"]       = "192.0.2.10";
		hosts["1"]["local_address"] = "172.18.0.2";
		hosts["1"]["machine"]       = "hst";
		hosts["3"]["isolation"]     = true;
		hs::zonehost::Options o;
		std::string           error;
		std::vector<std::string> args{"zonehost", "--host", "1-abc1234", "--like", "1", "--ports", "7075-7099"};
		std::vector<char*>    argv;
		for (auto& a : args) {
			argv.push_back(a.data());
		}
		TEST_ASSERT(hs::zonehost::ParseOptions(static_cast<int>(argv.size()), argv.data(), o, &error));
		const auto s = hs::zonehost::ParseSettings(defaults, hosts, o.SettingsKey());
		TEST_ASSERT_EQUALS(s.address, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(s.local_address, std::string("172.18.0.2"));
		TEST_ASSERT_EQUALS(s.machine, std::string("hst"));
		TEST_ASSERT(!s.isolation);
		// without --like: its own entry (none here)
		o.like.clear();
		TEST_ASSERT(hs::zonehost::ParseSettings(defaults, hosts, o.SettingsKey()).address.empty());
		std::vector<std::string> bad{"zonehost", "--host", "1", "--like", "no/such", "--ports", "7075-7099"};
		std::vector<char*>       bargv;
		for (auto& a : bad) {
			bargv.push_back(a.data());
		}
		TEST_ASSERT(!hs::zonehost::ParseOptions(static_cast<int>(bargv.size()), bargv.data(), o, &error));
	}

	// The pair's T is held from its start until the pair is done: the slots R's zones still need are reserved there and
	// T is not preferred; hs-control's push carries both and world's choice keeps the room (review finding: new boots
	// filled T and R's last zones could not move)
	void HoldTest()
	{
		Rig r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 2), Rig::Z("freporte", 0), Rig::Z("qcat", 1)}));
		int         status = 0;
		std::string error;
		auto        o    = Opt(kRelT);
		o.parallel_moves = 1;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		TEST_ASSERT(!r.holds.empty());
		TEST_ASSERT_EQUALS(r.holds.back().at("1-abc1234"), uint32_t{3});
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.roll.Tick(2000);
		r.AnswerMoves("1");
		r.roll.Tick(3000);
		TEST_ASSERT_EQUALS(r.holds.back().at("1-abc1234"), uint32_t{2}); // freporte moved
		r.AnswerMoves("1");
		r.roll.Tick(4000);
		r.AnswerMoves("1");
		r.roll.Tick(5000);
		r.Answer();
		r.roll.Tick(6000);
		TEST_ASSERT_EQUALS(r.roll.Json(6000)["state"], json("done"));
		TEST_ASSERT(r.holds.back().empty()); // released

		// hs-control: a held host is reserved and not preferred
		std::vector<json> pushes;
		json              hosts = json::array();
		hs::control::Cluster::Io io;
		io.hosts = [&hosts] { return hosts; };
		io.world = [&pushes](json body, hs::control::Cluster::Done) { pushes.push_back(std::move(body)); };
		io.db    = [](std::vector<hs::control::Cluster::Sql>) {};
		io.load  = [](std::function<void(std::vector<hs::placement::Placement>, bool)> done) { done({}, true); };
		hs::control::Cluster c(io, {});
		hosts.push_back(json{{"host", "1-abc1234"}, {"connected", true}, {"accepting", true}, {"release", kRelT},
		                     {"zones", json::array()}});
		c.Load(100);
		c.SetPreferredRelease(kRelT, 100);
		TEST_ASSERT_EQUALS(pushes.back()["prefer"], json::array({"1-abc1234"}));
		c.SetRollHold({{"1-abc1234", 19}}, 101);
		TEST_ASSERT(pushes.back()["prefer"].empty());
		TEST_ASSERT_EQUALS(pushes.back()["reserve"]["1-abc1234"], json(19));
		const auto n = pushes.size();
		c.SetRollHold({{"1-abc1234", 19}}, 102); // unchanged: no push
		TEST_ASSERT_EQUALS(pushes.size(), n);
		c.SetRollHold({}, 103);
		TEST_ASSERT_EQUALS(pushes.back()["prefer"], json::array({"1-abc1234"}));
		TEST_ASSERT(pushes.back()["reserve"].empty());

		// the push's reserve survives the wire; a bad one is refused
		hs::placement::Push p;
		p.reserve = {{"1-abc1234", 19}};
		hs::placement::Push back;
		TEST_ASSERT(hs::placement::ParsePush(hs::placement::PushJson(p), back, error));
		TEST_ASSERT_EQUALS(back.reserve.at("1-abc1234"), uint32_t{19});
		TEST_ASSERT(!hs::placement::ParsePush(json{{"reserve", json{{"x", -1}}}}, back, error));
		TEST_ASSERT(!hs::placement::ParsePush(json{{"reserve", json::array()}}, back, error));

		// world: T (max_zones 20) with one zone and 19 slots reserved takes no new boot, even when preferred
		hs::hosts::HostList l;
		auto                a = HelloOf("a");
		auto                t = HelloOf("t");
		hs::hosts::HostZone z;
		z.zone    = "qeynos";
		z.zone_id = 1;
		z.state   = "running";
		a.zones.push_back(z);
		a.zones.push_back(z);
		l.Hello(1, a, 0);
		l.Hello(2, t, 0);
		l.SetPreferredHosts({"t"});
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("t"));
		l.SetReservedSlots({{"t", 20}});
		TEST_ASSERT_EQUALS(l.Reserved(*l.Find("t")), uint32_t{20});
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("a"));
		l.SetReservedSlots({{"t", 19}}); // one slot over the reserve
		TEST_ASSERT_EQUALS(l.Choose()->hello.host, std::string("t"));
		l.SetReservedSlots({{"t", 20}});
		l.SetAccepting(1, false); // nowhere else: nothing, rather than the moves' room
		TEST_ASSERT(l.Choose() == nullptr);
	}

	// A roll that fails or is aborted puts the preferred release back to what it was; a done roll keeps its release
	void PreferRestoredTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(1);
		r.AddHost("1", "", json::array());
		auto o            = Opt(kRelT);
		o.start_timeout_s = 30;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		TEST_ASSERT_EQUALS(r.prefers.back(), std::string(kRelT));
		r.Answer();
		r.roll.Tick(31000); // T never says hello
		TEST_ASSERT_EQUALS(r.roll.Json(0)["state"], json("failed"));
		TEST_ASSERT_EQUALS(r.prefers.back(), std::string(""));

		// done onto T, then a roll onto R that is aborted: back to T
		Rig d;
		d.SetFree(1);
		d.AddHost("1", "", json::array());
		TEST_ASSERT(d.roll.Start(Opt(kRelT), "gm", d.Audit(), 0, status, error));
		d.Answer();
		d.AddHost("1-abc1234", kRelT, json::array());
		d.roll.Tick(1000);
		d.Answer();
		d.roll.Tick(2000);
		d.roll.Tick(3000);
		d.Answer();
		d.roll.Tick(4000);
		TEST_ASSERT_EQUALS(d.roll.Json(4000)["state"], json("done"));
		TEST_ASSERT_EQUALS(d.prefers.back(), std::string(kRelT));
		d.hosts.erase(d.hosts.begin());
		TEST_ASSERT(d.roll.Start(Opt(kRelR), "gm", d.Audit(), 5000, status, error));
		TEST_ASSERT_EQUALS(d.prefers.back(), std::string(kRelR));
		TEST_ASSERT(d.roll.Abort("gm", 5000, error));
		d.Answer(); // its proc.start was out: the roll ends when it is answered
		TEST_ASSERT_EQUALS(d.roll.Json(5000)["state"], json("aborted"));
		TEST_ASSERT_EQUALS(d.prefers.back(), std::string(kRelT));
	}

	// The R hosts a roll holds drained are saved; a restarted hs-control's Recover undrains them once their link is
	// up, and no roll starts before that (review finding: R's deadline kicked its players after an hs-control restart)
	void RecoverTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		TEST_ASSERT(r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		TEST_ASSERT(!r.saves.empty());
		const auto saved = r.saves.back(); // saved when the drain went out, before its answer
		TEST_ASSERT_EQUALS(saved["drained"].size(), size_t{1});
		TEST_ASSERT_EQUALS(saved["drained"][0]["host"], json("1"));
		r.Answer();
		r.roll.Tick(2000);
		TEST_ASSERT_EQUALS(r.saves.back()["drained"][0]["deadline_at_ms"], json(1000 + 900000));

		// hs-control restarts: host 1 is not linked yet
		Rig n;
		n.SetFree(1);
		n.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		(*n.Host("1"))["connected"] = false;
		n.roll.Recover(r.saves.back(), 3000);
		TEST_ASSERT(n.roll.Recovering());
		TEST_ASSERT(!n.roll.Start(Opt(kRelT), "gm", n.Audit(), 3000, status, error));
		TEST_ASSERT_EQUALS(status, 409);
		n.roll.Tick(4000);
		TEST_ASSERT(n.undrains.empty());
		(*n.Host("1"))["connected"] = true;
		(*n.Host("1"))["accepting"] = false; // still draining
		n.undrain_ok                = false;
		n.roll.Tick(5000);
		TEST_ASSERT_EQUALS(n.undrains.size(), size_t{1});
		n.undrain_ok = true;
		n.roll.Tick(6000); // tried again after kOrphanRetryS
		TEST_ASSERT_EQUALS(n.undrains.size(), size_t{1});
		n.roll.Tick(5000 + Roll::kOrphanRetryS * 1000);
		TEST_ASSERT_EQUALS(n.undrains.size(), size_t{2});
		TEST_ASSERT(!n.roll.Recovering());
		TEST_ASSERT(n.saves.back()["drained"].empty()); // the file goes
		TEST_ASSERT_EQUALS(n.roll.Json(0)["state"], json("none"));

		// a host undrained by hand, or one that does not come back before its deadline: nothing to do
		Rig m;
		m.SetFree(1);
		m.AddHost("1", "", json::array());
		m.AddHost("2", "", json::array());
		(*m.Host("2"))["connected"] = false;
		m.roll.Recover(json{{"roll", 1}, {"drained", json::array({json{{"host", "1"}, {"deadline_at_ms", 10000}},
		                                                          json{{"host", "2"}, {"deadline_at_ms", 10000}}})}}, 0);
		m.roll.Tick(1000);
		TEST_ASSERT(m.undrains.empty());
		TEST_ASSERT(m.roll.Recovering()); // 2
		m.roll.Tick(10000 + Roll::kEmptyGraceS * 1000 + 1);
		TEST_ASSERT(!m.roll.Recovering());
		TEST_ASSERT(m.undrains.empty());
		m.roll.Recover(json("junk"), 0);
		TEST_ASSERT(!m.roll.Recovering());
	}

	// A failed move waits kRetryBackoffS before its second try; a refusal before the move was sent is not a try
	void BackoffTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		TEST_ASSERT(r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.move_refuse["qeynos2"] = 3;
		r.move_fail["qeynos2"]   = 0;
		int64_t now              = 2000;
		for (int i = 0; i < 3; ++i) {
			r.roll.Tick(now);
			TEST_ASSERT_EQUALS(r.moves.size(), size_t(i + 1));
			r.AnswerMoves("1");
			r.roll.Tick(now + 5000); // not yet
			TEST_ASSERT_EQUALS(r.moves.size(), size_t(i + 1));
			now += Roll::kRetryBackoffS * 1000;
		}
		TEST_ASSERT(r.roll.Running());
		r.roll.Tick(now);
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{4});
		auto z = r.roll.Json(now)["pairs"][0]["zones"][0];
		TEST_ASSERT_EQUALS(z["tries"], json(1)); // the refusals were not tries
		TEST_ASSERT_EQUALS(z["refusals"], json(3));
		r.AnswerMoves("1");
		r.roll.Tick(now + 1000);
		TEST_ASSERT_EQUALS(r.roll.Json(0)["pairs"][0]["moved"], json(1));
	}

	// Without cold_ok a zone whose second try fails pauses the pair: after the moves in flight the roll fails and R
	// is undrained (nobody kicked); with cold_ok it is left to the deadline (MoveFailureTest)
	void PauseTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 0), Rig::Z("qcat", 1), Rig::Z("soldungb", 5)}));
		TEST_ASSERT(r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.move_fail["qeynos2"] = 2;
		r.roll.Tick(2000); // qeynos2 and qcat
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{2});
		r.AnswerMoves("1"); // qeynos2 fails, qcat moves
		r.roll.Tick(3000);  // soldungb
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{3});
		r.roll.Tick(13000); // qeynos2's second try
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{4});
		// qeynos2 fails again while soldungb is in flight: the pair waits for it, starts nothing new
		auto dones = std::move(r.move_done);
		r.move_done.clear();
		Roll::MoveResult bad;
		bad.reason = "a raid zone said do not move";
		dones[1](bad); // qeynos2 (the later one)
		r.roll.Tick(14000);
		TEST_ASSERT(r.roll.Running());
		TEST_ASSERT(r.undrains.empty());
		Roll::MoveResult good;
		good.ok = true;
		r.MoveZone("soldungb", "1", "1-abc1234");
		dones[0](good);
		r.roll.Tick(15000);
		const auto j = r.roll.Json(15000);
		TEST_ASSERT_EQUALS(j["state"], json("failed"));
		TEST_ASSERT(j["message"].get<std::string>().find("could not be moved") != std::string::npos);
		TEST_ASSERT_EQUALS(j["pairs"][0]["moved"], json(2));
		TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1}); // qeynos2 stays on 1, which takes zones again
		TEST_ASSERT(r.stops.empty());
		TEST_ASSERT_EQUALS(r.moves.size(), size_t{4});
	}

	// An abort in the empty phase (cold_ok, a zone left) ends the roll at once and undrains R: no kick at the deadline
	void AbortEmptyTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(1);
		r.AddHost("1", "", json::array({Rig::Z("qeynos2", 1)}));
		auto o    = Opt(kRelT);
		o.cold_ok = true;
		TEST_ASSERT(r.roll.Start(o, "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		r.move_fail["qeynos2"] = 2;
		r.roll.Tick(2000);
		r.AnswerMoves("1");
		r.roll.Tick(13000);
		r.AnswerMoves("1");
		r.roll.Tick(14000);
		TEST_ASSERT_EQUALS(r.roll.Json(0)["pairs"][0]["phase"], json("empty"));
		TEST_ASSERT(r.roll.Abort("admin", 15000, error));
		const auto j = r.roll.Json(15000);
		TEST_ASSERT_EQUALS(j["state"], json("aborted"));
		TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1});
		TEST_ASSERT(r.stops.empty());
	}

	// A T host up on T from a roll that failed before is adopted: no start, straight to its hello and the drain
	void AdoptTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(0); // no block needed
		r.AddHost("2", "", json::array({Rig::Z("qcat", 1)}));
		r.AddHost("2-abc1234", kRelT, json::array({Rig::Z("freporte", 2)}));
		TEST_ASSERT(r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		const auto j = r.roll.Json(0);
		TEST_ASSERT_EQUALS(j["pairs"].size(), size_t{1}); // 2-abc1234 itself runs T: not rolled
		TEST_ASSERT_EQUALS(j["pairs"][0]["adopted"], json(true));
		TEST_ASSERT(r.starts.empty());
		TEST_ASSERT_EQUALS(r.drains.size(), size_t{1});
		TEST_ASSERT_EQUALS(r.drains[0].first, std::string("2"));
		Rig back;
		back.SetFree(0);
		back.AddHost("2", kRelR, json::array());
		back.AddHost("2-abc1234", kRelT, json::array({Rig::Z("qcat", 1)}));
		TEST_ASSERT(back.roll.Start(Opt(kRelR), "gm", back.Audit(), 0, status, error));
		TEST_ASSERT_EQUALS(back.roll.Json(0)["pairs"][0]["adopted"], json(true));
		TEST_ASSERT(back.starts.empty());
		// one on T on another node is not
		Rig s;
		s.SetFree(1);
		s.AddHost("2", "", json::array());
		s.AddHost("2-abc1234", kRelT, json::array());
		(*s.Host("2-abc1234"))["node"] = "other";
		TEST_ASSERT(!s.roll.Start(Opt(kRelT, {"2"}), "gm", s.Audit(), 0, status, error));
		TEST_ASSERT_EQUALS(status, 409);
	}

	// A drain whose answer does not come in time fails the roll and still undrains R (it may have taken the drain)
	void UnansweredDrainTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(1);
		r.AddHost("1", "", json::array()); // even with no zone: an empty host keeps no 900 s deadline nobody undoes
		r.drain_ok = false;
		TEST_ASSERT(r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		r.Answer();
		r.AddHost("1-abc1234", kRelT, json::array());
		r.roll.Tick(1000);
		r.Answer();
		TEST_ASSERT_EQUALS(r.roll.Json(0)["state"], json("failed"));
		TEST_ASSERT_EQUALS(r.undrains.size(), size_t{1});
		TEST_ASSERT(r.saves.back()["drained"].empty());
	}

	// A host name whose T name would be cut is refused, as are two hosts that would get the same T name
	void LongNameTest()
	{
		int         status = 0;
		std::string error;
		Rig         r;
		r.SetFree(2);
		r.AddHost("frankfurt-west-host-a", "", json::array());
		TEST_ASSERT(!r.roll.Start(Opt(kRelT), "gm", r.Audit(), 0, status, error));
		TEST_ASSERT_EQUALS(status, 409);
		TEST_ASSERT(error.find("at most 16 characters") != std::string::npos);
		Rig s;
		s.SetFree(2);
		s.AddHost("frankfurt-west-a", "", json::array()); // 16: fine
		TEST_ASSERT(s.roll.Start(Opt(kRelT), "gm", s.Audit(), 0, status, error));
		TEST_ASSERT_EQUALS(s.roll.Json(0)["pairs"][0]["t_host"], json("frankfurt-west-a-abc1234"));
		TEST_ASSERT_EQUALS(Roll::BaseOf("frankfurt-west-a-abc1234"), std::string("frankfurt-west-a"));
		Rig d;
		d.SetFree(2);
		d.AddHost("1", "", json::array());
		d.AddHost("1-1111111", kRelR, json::array());
		TEST_ASSERT(!d.roll.Start(Opt(kRelT), "gm", d.Audit(), 0, status, error));
		TEST_ASSERT(error.find("would both be replaced") != std::string::npos);
	}

	static hs::hosts::HostHello HelloOf(const std::string& name)
	{
		hs::hosts::HostHello h;
		h.host      = name;
		h.port_low  = 7050;
		h.port_high = 7074;
		h.max_zones = 20;
		h.build     = "b1";
		return h;
	}
};
