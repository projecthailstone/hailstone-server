#pragma once

// Crash takeover (docs/server/zone-state.md 9, 10, 11.4; slice S5-20).
//
// ZoneTakeoverTest: zone.takeover's request and answer; hs-control's decision (Decider): an exited primary is taken
// over at once at the epoch read, a lost one once its lease has passed (the take then needs the lease expired), a
// link that comes back with the same process cancels, a hello with a new pid is an exit, an abandoned zone waits for
// its lease, a zone that runs again is no takeover, and the give-ups (no backup, backup not connected, no owner row,
// the epoch moved, no answer); hs-control's Takeovers with stand-in I/O (proc.exit to zone.takeover to the answer,
// a stop is no exit); the backup's take (TakeOver on a scripted hs_zone_owner: the epoch, a live lease, a renewal
// between the read and the take); the lease move (TakeoverLeases on MemoryStore, its SQL); the copy-or-DB rule by
// save_seq (TakeoverUsesRecord); CR6 case D's own spawn rule (ResyncCarriesOwnSpawn).

#include "common/hailstone/resync.h"
#include "common/hailstone_resume.h"
#include "common/hs_lease.h"
#include "common/hs_zone_copy.h"
#include "common/hs_zone_owner.h"
#include "common/hs_zone_takeover.h"
#include "common/zone_state/player_records.h"
#include "common/zone_state/format.h"
#include "cppunit/cpptest.h"
#include "hs-control/takeover.h"
#include "tests/zone_owner_test.h"

#include <string>
#include <vector>

namespace zone_takeover_test {

namespace zt = hs::zone_takeover;
using json   = nlohmann::json;

// Hosts as HostLinks::Json()["hosts"] lists them
inline json Host(const std::string &name, bool connected, int pid, const std::vector<std::string> &zones)
{
	json z = json::array();
	for (const auto &n : zones) {
		z.push_back(json{{"zone", n}, {"zone_id", 1}, {"instance_id", 0}, {"static", true}});
	}
	return json{{"host", name}, {"connected", connected}, {"pid", pid}, {"zones", z}};
}

inline hs::zone_copy::Assignment Assign(const std::string &primary, const std::string &zone, const std::string &backup)
{
	hs::zone_copy::Assignment a;
	a.host        = primary;
	a.zone        = zone;
	a.zone_id     = 1;
	a.instance_id = 0;
	a.backup      = backup;
	return a;
}

inline zt::OwnerRow Row(uint64_t epoch, bool live, const std::string &host = "A")
{
	zt::OwnerRow r;
	r.read  = true;
	r.found = true;
	r.epoch = epoch;
	r.host  = host;
	r.live  = live;
	return r;
}

} // namespace zone_takeover_test

class ZoneTakeoverTest : public Test::Suite {
	typedef void (ZoneTakeoverTest::*TestFunction)(void);

public:
	ZoneTakeoverTest()
	{
		TEST_ADD(ZoneTakeoverTest::RequestJsonTest);
		TEST_ADD(ZoneTakeoverTest::ResultJsonTest);
		TEST_ADD(ZoneTakeoverTest::ExitedTakenAtOnceTest);
		TEST_ADD(ZoneTakeoverTest::LostWaitsForLeaseTest);
		TEST_ADD(ZoneTakeoverTest::HelloTest);
		TEST_ADD(ZoneTakeoverTest::AbandonedTest);
		TEST_ADD(ZoneTakeoverTest::RunsAgainTest);
		TEST_ADD(ZoneTakeoverTest::GiveUpTest);
		TEST_ADD(ZoneTakeoverTest::TakeoversIoTest);
		TEST_ADD(ZoneTakeoverTest::TakeOverSqlTest);
		TEST_ADD(ZoneTakeoverTest::TakeOverTest);
		TEST_ADD(ZoneTakeoverTest::LeaseMoveTest);
		TEST_ADD(ZoneTakeoverTest::SaveSeqRuleTest);
		TEST_ADD(ZoneTakeoverTest::OwnSpawnTest);
	}

private:
	using json = nlohmann::json;

	// A decider that knows qeynos on A (pid 100) with backup B; both connected
	static void Know(hs::zone_takeover::Decider &d, const std::string &backup = "B", bool b_connected = true)
	{
		using namespace zone_takeover_test;
		d.Observe(json::array({Host("A", true, 100, {"qeynos"}), Host("B", b_connected, 200, {})}),
			{Assign("A", "qeynos", backup)}, 1000);
	}

	static std::vector<hs::zone_takeover::Decider::Action> Of(const std::vector<hs::zone_takeover::Decider::Action> &v,
		hs::zone_takeover::Decider::Action::Kind k)
	{
		std::vector<hs::zone_takeover::Decider::Action> out;
		for (const auto &a : v) {
			if (a.kind == k) {
				out.push_back(a);
			}
		}
		return out;
	}

	void RequestJsonTest()
	{
		namespace zt = hs::zone_takeover;
		zt::Request r;
		r.zone            = "qeynos";
		r.zone_id         = 1;
		r.instance_id     = 3;
		r.is_static       = true;
		r.epoch           = 7;
		r.require_expired = true;
		r.from_host       = "A";
		r.cause           = zt::Cause::Abandoned;
		r.takeover_id     = 4;
		r.detected_ms     = 1200;
		const json j = zt::RequestJson(r);
		TEST_ASSERT_EQUALS(std::string("zone.takeover"), j.value("op", std::string()));
		zt::Request back;
		std::string error;
		TEST_ASSERT_MSG(zt::ParseRequest(j, back, error), error.c_str());
		TEST_ASSERT_EQUALS(back.zone, r.zone);
		TEST_ASSERT_EQUALS(back.zone_id, 1u);
		TEST_ASSERT_EQUALS(back.instance_id, 3u);
		TEST_ASSERT(back.is_static);
		TEST_ASSERT_EQUALS(back.epoch, 7ull);
		TEST_ASSERT(back.require_expired);
		TEST_ASSERT_EQUALS(back.from_host, std::string("A"));
		TEST_ASSERT(back.cause == zt::Cause::Abandoned);
		TEST_ASSERT_EQUALS(back.takeover_id, 4u);
		TEST_ASSERT_EQUALS(back.detected_ms, 1200ull);
		hs::zone_state::Header h;
		h.zone_id = 1;
		h.instance_id = 3;
		h.epoch = 7;
		TEST_ASSERT(zt::MatchesCopy(back, "A", h));
		TEST_ASSERT(!zt::MatchesCopy(back, "B", h));
		h.epoch = 6;
		TEST_ASSERT(!zt::MatchesCopy(back, "A", h));
		h.epoch = 7;
		h.instance_id = 0;
		TEST_ASSERT(!zt::MatchesCopy(back, "A", h));
		h.instance_id = 3;
		h.zone_id = 2;
		TEST_ASSERT(!zt::MatchesCopy(back, "A", h));

		// refused: no primary, no zone, no epoch, an unknown cause
		json bad = j;
		bad.erase("from_host");
		TEST_ASSERT(!zt::ParseRequest(bad, back, error));
		bad = j;
		bad.erase("zone");
		TEST_ASSERT(!zt::ParseRequest(bad, back, error));
		bad          = j;
		bad["epoch"] = 0;
		TEST_ASSERT(!zt::ParseRequest(bad, back, error));
		bad          = j;
		bad["cause"] = "bored";
		TEST_ASSERT(!zt::ParseRequest(bad, back, error));
		TEST_ASSERT(!zt::ParseRequest(json::array(), back, error));
		zt::Cause c;
		TEST_ASSERT(zt::ParseCause("exited", c) && c == zt::Cause::Exited);
		TEST_ASSERT_EQUALS(std::string(zt::CauseName(zt::Cause::Lost)), std::string("lost"));
	}

	void ResultJsonTest()
	{
		namespace zt = hs::zone_takeover;
		zt::Result r;
		r.ok           = true;
		r.epoch        = 8;
		r.uid_era      = 1765584001;
		r.seq          = 900;
		r.digest       = 0xabcdefull;
		r.players      = 3;
		r.leases_moved = 2;
		r.effects      = 5;
		r.credits      = 1;
		r.boot_ms      = 300;
		r.take_ms      = 12;
		r.load_ms      = 140;
		r.total_ms     = 470;
		const json j = zt::ResultJson(r);
		TEST_ASSERT(!j.contains("reason"));
		TEST_ASSERT_EQUALS(j["timings"]["total_ms"].get<uint64_t>(), 470ull);
		zt::Result back;
		TEST_ASSERT(zt::ParseResult(j, back));
		TEST_ASSERT(back.ok);
		TEST_ASSERT_EQUALS(back.epoch, 8ull);
		TEST_ASSERT_EQUALS(back.uid_era, 1765584001u);
		TEST_ASSERT_EQUALS(back.seq, 900ull);
		TEST_ASSERT_EQUALS(back.digest, 0xabcdefull);
		TEST_ASSERT_EQUALS(back.players, 3u);
		TEST_ASSERT_EQUALS(back.leases_moved, 2u);
		TEST_ASSERT_EQUALS(back.effects, 5u);
		TEST_ASSERT_EQUALS(back.credits, 1u);
		TEST_ASSERT_EQUALS(back.boot_ms, 300ull);
		TEST_ASSERT_EQUALS(back.take_ms, 12ull);
		TEST_ASSERT_EQUALS(back.load_ms, 140ull);
		zt::Result no;
		no.reason = "this host holds no good copy of the zone";
		const json n = zt::ResultJson(no);
		TEST_ASSERT_EQUALS(n.value("reason", std::string()), no.reason);
		TEST_ASSERT(zt::ParseResult(n, back));
		TEST_ASSERT(!back.ok);
		TEST_ASSERT_EQUALS(back.reason, no.reason);
		TEST_ASSERT(!zt::ParseResult(json::array(), back));
	}

	void ExitedTakenAtOnceTest()
	{
		namespace zt = hs::zone_takeover;
		using K      = zt::Decider::Action::Kind;
		zt::Decider d;
		Know(d);
		const std::string key = zt::Decider::Key("qeynos", 0);
		TEST_ASSERT(d.Knows(key));
		TEST_ASSERT(d.Tick(1100).empty()); // nothing is wrong
		// an exit of another run of the host is not this zone's
		d.ProcExit("A", 99, "crash", 1200);
		TEST_ASSERT(!d.IsCandidate(key));
		d.ProcExit("A", 100, "crash", 1200);
		TEST_ASSERT(d.IsCandidate(key));
		auto acts = d.Tick(1200);
		TEST_ASSERT_EQUALS(acts.size(), size_t(1));
		TEST_ASSERT(acts[0].kind == K::ReadLease);
		TEST_ASSERT_EQUALS(acts[0].request.zone_id, 1u);
		TEST_ASSERT(d.Tick(1210).empty()); // the read is out
		d.LeaseRead(key, zone_takeover_test::Row(5, true), 1230);
		acts = d.Tick(1230);
		TEST_ASSERT_EQUALS(acts.size(), size_t(1));
		TEST_ASSERT(acts[0].kind == K::Takeover);
		TEST_ASSERT_EQUALS(acts[0].backup, std::string("B"));
		TEST_ASSERT_EQUALS(acts[0].request.epoch, 5ull);
		TEST_ASSERT(!acts[0].request.require_expired); // the process is gone: its live lease does not matter
		TEST_ASSERT(acts[0].request.cause == zt::Cause::Exited);
		TEST_ASSERT_EQUALS(acts[0].request.from_host, std::string("A"));
		TEST_ASSERT(acts[0].request.is_static);
		TEST_ASSERT_EQUALS(acts[0].request.detected_ms, 30ull);
		TEST_ASSERT(d.Tick(1300).empty()); // asked once
		zt::Result r;
		r.ok    = true;
		r.epoch = 6;
		d.Answered(key, r, true, "", 1700);
		TEST_ASSERT(!d.IsCandidate(key));
		TEST_ASSERT(!d.Knows(key));
		const json j = d.Json(1700);
		TEST_ASSERT_EQUALS(j["recent"].size(), size_t(1));
		TEST_ASSERT(j["recent"][0]["ok"].get<bool>());
	}

	void LostWaitsForLeaseTest()
	{
		namespace zt = hs::zone_takeover;
		using K      = zt::Decider::Action::Kind;
		zt::Decider d;
		Know(d);
		const std::string key = zt::Decider::Key("qeynos", 0);
		d.HostLost("A", 2000);
		TEST_ASSERT(d.IsCandidate(key));
		auto acts = d.Tick(2000);
		TEST_ASSERT_EQUALS(acts.size(), size_t(1));
		TEST_ASSERT(acts[0].kind == K::ReadLease);
		d.LeaseRead(key, zone_takeover_test::Row(5, true), 2010);
		TEST_ASSERT(d.Tick(2100).empty()); // live: read again after kReadFastMs
		acts = d.Tick(2010 + zt::Decider::kReadFastMs);
		TEST_ASSERT_EQUALS(acts.size(), size_t(1));
		TEST_ASSERT(acts[0].kind == K::ReadLease);
		// a failed read is tried again
		zt::OwnerRow failed;
		d.LeaseRead(key, failed, 2300);
		acts = d.Tick(2300 + zt::Decider::kReadFastMs);
		TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::ReadLease);
		d.LeaseRead(key, zone_takeover_test::Row(5, false), 5100);
		acts = d.Tick(5100);
		TEST_ASSERT_EQUALS(acts.size(), size_t(1));
		TEST_ASSERT(acts[0].kind == K::Takeover);
		TEST_ASSERT(acts[0].request.require_expired); // decided on the lease alone
		TEST_ASSERT(acts[0].request.cause == zt::Cause::Lost);
		TEST_ASSERT_EQUALS(acts[0].request.epoch, 5ull);
		zt::Decider late;
		Know(late);
		late.HostLost("A", 1000);
		late.Tick(1000, 100);
		late.LeaseRead(key, zone_takeover_test::Row(5, false), 1001);
		TEST_ASSERT(late.Tick(1001, 100).empty());
		late.ProcExit("A", 100, "hang", 1010);
		auto after_exit = late.Tick(1010, 100);
		TEST_ASSERT(after_exit.size() == 1 && after_exit.front().request.cause == zt::Cause::Exited);
		// hs-node's exit report while it waits makes it an exit
		zt::Decider e;
		Know(e);
		e.HostLost("A", 2000);
		e.Tick(2000);
		e.LeaseRead(key, zone_takeover_test::Row(5, true), 2010);
		e.ProcExit("A", 100, "crash", 2050);
		acts = e.Tick(2050);
		TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::Takeover);
		TEST_ASSERT(!acts[0].request.require_expired);
		TEST_ASSERT(acts[0].request.cause == zt::Cause::Exited);
		// past the fast window the reads slow down
		zt::Decider s;
		Know(s);
		s.HostLost("A", 0);
		s.Tick(0);
		s.LeaseRead(key, zone_takeover_test::Row(5, true), zt::Decider::kFastWindowMs + 10);
		TEST_ASSERT(s.Tick(zt::Decider::kFastWindowMs + 10 + zt::Decider::kReadFastMs).empty());
		TEST_ASSERT_EQUALS(s.Tick(zt::Decider::kFastWindowMs + 10 + zt::Decider::kReadSlowMs).size(), size_t(1));
	}

	void HelloTest()
	{
		namespace zt = hs::zone_takeover;
		using K      = zt::Decider::Action::Kind;
		const std::string key = zt::Decider::Key("qeynos", 0);
		// the same process: its link came back
		zt::Decider d;
		Know(d);
		d.HostLost("A", 2000);
		d.HostHello("A", 100, 2100);
		TEST_ASSERT(!d.IsCandidate(key));
		TEST_ASSERT_EQUALS(d.Json(2100)["recent"].size(), size_t(1));
		// another pid: hs-node restarted the host, the process that ran the zone is gone
		zt::Decider n;
		Know(n);
		n.HostLost("A", 2000);
		n.HostHello("A", 101, 2100);
		TEST_ASSERT(n.IsCandidate(key));
		auto acts = n.Tick(2100);
		TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::ReadLease);
		n.LeaseRead(key, zone_takeover_test::Row(5, true), 2110);
		acts = n.Tick(2110);
		TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::Takeover && !acts[0].request.require_expired);
		// a hello with a new pid before the loss was seen
		zt::Decider h;
		Know(h);
		h.HostHello("A", 102, 2100);
		TEST_ASSERT(h.IsCandidate(key));
	}

	void AbandonedTest()
	{
		namespace zt = hs::zone_takeover;
		using K      = zt::Decider::Action::Kind;
		const std::string key = zt::Decider::Key("qeynos", 0);
		zt::Decider d;
		Know(d);
		d.ZoneStopped("B", "qeynos", 0, "abandon", 2000); // not its primary
		TEST_ASSERT(!d.IsCandidate(key));
		d.ZoneStopped("A", "qeynos", 0, "abandon", 2000);
		TEST_ASSERT(d.IsCandidate(key));
		d.Tick(2000);
		d.LeaseRead(key, zone_takeover_test::Row(5, false), 2010);
		auto acts = d.Tick(2010);
		TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::Takeover);
		TEST_ASSERT(acts[0].request.cause == zt::Cause::Abandoned);
		TEST_ASSERT(acts[0].request.require_expired);
		// a clean stop forgets the zone: a later loss of A is not its takeover
		zt::Decider c;
		Know(c);
		c.ZoneStopped("A", "qeynos", 0, "idle", 2000);
		TEST_ASSERT(!c.Knows(key));
		c.HostLost("A", 2100);
		TEST_ASSERT(!c.IsCandidate(key));
	}

	void RunsAgainTest()
	{
		namespace zt = hs::zone_takeover;
		using namespace zone_takeover_test;
		const std::string key = zt::Decider::Key("qeynos", 0);
		zt::Decider d;
		Know(d);
		d.HostLost("A", 2000);
		TEST_ASSERT(d.IsCandidate(key));
		// world booted it fresh on C before any takeover was asked
		d.Observe(json::array({Host("A", false, 100, {}), Host("B", true, 200, {}), Host("C", true, 300, {"qeynos"})}),
			{}, 2100);
		TEST_ASSERT(!d.IsCandidate(key));
		// a zone on two hosts (a move) is not learnt
		zt::Decider m;
		m.Observe(json::array({Host("A", true, 100, {"qeynos"}), Host("B", true, 200, {"qeynos"})}),
			{Assign("A", "qeynos", "B")}, 1000);
		TEST_ASSERT(!m.Knows(key));
		// a zone moved off its connected primary is forgotten
		zt::Decider f;
		Know(f);
		f.Observe(json::array({Host("A", true, 100, {}), Host("B", true, 200, {})}), {}, 1100);
		TEST_ASSERT(!f.Knows(key));
		// a lost host's zones stay known while their loss is decided
		zt::Decider l;
		Know(l);
		l.Observe(json::array({Host("A", false, 100, {"qeynos"}), Host("B", true, 200, {})}), {}, 1100);
		TEST_ASSERT(l.Knows(key));
	}

	void GiveUpTest()
	{
		namespace zt = hs::zone_takeover;
		using K      = zt::Decider::Action::Kind;
		const std::string key = zt::Decider::Key("qeynos", 0);
		{ // no backup
			zt::Decider d;
			Know(d, "");
			d.ProcExit("A", 100, "crash", 2000);
			auto acts = d.Tick(2000);
			TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::GaveUp);
			TEST_ASSERT(!d.IsCandidate(key));
		}
		{ // its backup is not connected
			zt::Decider d;
			Know(d, "B", false);
			d.ProcExit("A", 100, "crash", 2000);
			auto acts = d.Tick(2000);
			TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::GaveUp);
		}
		{ // no owner row (the zone never took an epoch)
			zt::Decider d;
			Know(d);
			d.ProcExit("A", 100, "crash", 2000);
			d.Tick(2000);
			zt::OwnerRow none;
			none.read = true;
			d.LeaseRead(key, none, 2010);
			auto acts = d.Tick(2010);
			TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::GaveUp);
		}
		{ // the epoch moved between two reads: another owner took the zone
			zt::Decider d;
			Know(d);
			d.HostLost("A", 2000);
			d.Tick(2000);
			d.LeaseRead(key, zone_takeover_test::Row(5, true), 2010);
			d.Tick(2300);
			d.LeaseRead(key, zone_takeover_test::Row(6, true, "C"), 2310);
			auto acts = d.Tick(2310);
			TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::GaveUp);
		}
		{ // no answer from the backup
			zt::Decider d;
			Know(d);
			d.ProcExit("A", 100, "crash", 2000);
			d.Tick(2000);
			d.LeaseRead(key, zone_takeover_test::Row(5, true), 2010);
			TEST_ASSERT(Of(d.Tick(2010), K::Takeover).size() == 1);
			TEST_ASSERT(d.Tick(2010 + zt::Decider::kAnswerWaitMs - 1).empty());
			auto acts = d.Tick(2010 + zt::Decider::kAnswerWaitMs);
			TEST_ASSERT(acts.size() == 1 && acts[0].kind == K::GaveUp);
			TEST_ASSERT(!d.IsCandidate(key));
		}
		{ // the backup refused
			zt::Decider d;
			Know(d);
			d.ProcExit("A", 100, "crash", 2000);
			d.Tick(2000);
			d.LeaseRead(key, zone_takeover_test::Row(5, true), 2010);
			d.Tick(2010);
			zt::Result r;
			r.reason = "this host holds no good copy of the zone";
			d.Answered(key, r, true, "", 2100);
			TEST_ASSERT(!d.IsCandidate(key));
			const json j = d.Json(2100);
			TEST_ASSERT(!j["recent"][0]["ok"].get<bool>());
			TEST_ASSERT(j["recent"][0]["what"].get<std::string>().find("no good copy") != std::string::npos);
		}
	}

	void TakeoversIoTest()
	{
		namespace zt = hs::zone_takeover;
		using namespace zone_takeover_test;
		struct Sent {
			std::string host, op;
			json        body;
			hs::control::Takeovers::Done done;
		};
		std::vector<Sent>  sent;
		std::vector<json>  published;
		std::vector<std::string> lines;
		int                reads = 0;
		json               hosts = json::array({Host("A", true, 100, {"qeynos"}), Host("B", true, 200, {})});
		uint64_t           clock = 1000;
		hs::control::Takeovers::Io io;
		io.host = [&](const std::string &h, const std::string &op, json body, hs::control::Takeovers::Done done, uint64_t) {
			sent.push_back(Sent{h, op, std::move(body), std::move(done)});
		};
		io.hosts = [&] { return hosts; };
		io.sent  = [] { return std::vector<hs::zone_copy::Assignment>{Assign("A", "qeynos", "B")}; };
		io.owner = [&](uint32_t zone_id, uint32_t inst, std::function<void(zt::OwnerRow)> done) {
			++reads;
			TEST_ASSERT_EQUALS(zone_id, 1u);
			TEST_ASSERT_EQUALS(inst, 0u);
			done(Row(5, true));
		};
		io.publish = [&](const json &e) { published.push_back(e); };
		io.log     = [&](bool, const std::string &l) { lines.push_back(l); };
		io.clock   = [&] { return clock; };
		hs::control::Takeovers t(io);
		t.Tick(1000);
		TEST_ASSERT(t.Decider().Knows(zt::Decider::Key("qeynos", 0)));
		// an asked-for stop is no exit
		t.OnProcExit(json{{"node", "n1"}, {"name", "zonehost-a"}, {"pid", 100}, {"reason", "stop"}}, "A", 1100);
		TEST_ASSERT(sent.empty());
		TEST_ASSERT_EQUALS(t.Decider().Candidates(), size_t(0));
		// a crash: the lease read, then zone.takeover to the backup at the epoch read
		hosts = json::array({Host("A", false, 100, {"qeynos"}), Host("B", true, 200, {})});
		clock = 1200;
		t.OnProcExit(json{{"node", "n1"}, {"name", "zonehost-a"}, {"pid", 100}, {"reason", "crash"}}, "A", 1200);
		t.Tick(1200);
		TEST_ASSERT(reads >= 1);
		TEST_ASSERT_EQUALS(sent.size(), size_t(1));
		TEST_ASSERT_EQUALS(sent[0].host, std::string("B"));
		TEST_ASSERT_EQUALS(sent[0].op, std::string("zone.takeover"));
		TEST_ASSERT_EQUALS(sent[0].body["epoch"].get<uint64_t>(), 5ull);
		TEST_ASSERT_EQUALS(sent[0].body["cause"].get<std::string>(), std::string("exited"));
		TEST_ASSERT(!sent[0].body["require_expired"].get<bool>());
		TEST_ASSERT(!published.empty() && published.back()["stage"] == "asked");
		TEST_ASSERT_EQUALS(published.back()["op"].get<std::string>(), std::string("zone.takeover"));
		// the answer
		zt::Result r;
		r.ok    = true;
		r.epoch = 6;
		hs::control::Takeovers::Result res;
		res.answered = true;
		res.status   = hs::control::protocol::Status::Ok;
		res.body     = zt::ResultJson(r);
		clock        = 1900;
		sent[0].done(res);
		TEST_ASSERT(published.back()["stage"] == "done");
		TEST_ASSERT(published.back()["ok"].get<bool>());
		TEST_ASSERT_EQUALS(t.Decider().Candidates(), size_t(0));
		t.Tick(2000);
		TEST_ASSERT_EQUALS(sent.size(), size_t(1)); // once
		TEST_ASSERT(!lines.empty());
		TEST_ASSERT_EQUALS(t.Json(2000)["recent"].size(), size_t(1));
	}

	void TakeOverSqlTest()
	{
		namespace zo = hs::zone_owner;
		const std::string plain = zo::TakeOverSql(1, 0, 5, false, "B-1", 3000);
		const std::string exp   = zo::TakeOverSql(1, 0, 5, true, "B-1", 3000);
		TEST_ASSERT_EQUALS(plain, zo::TakeSql(1, 0, 5, "B-1", 3000));
		TEST_ASSERT_EQUALS(exp, plain + " AND `lease_until` <= NOW(3)");
	}

	void TakeOverTest()
	{
		namespace zo = hs::zone_owner;
		using zone_owner_test::FakeOwnerDb;
		{ // the old owner's lease has passed: taken at E+1
			FakeOwnerDb db;
			db.At(1, 0) = {5, "A-100", 1765584000, db.now - 10};
			const auto t = zo::TakeOver(db, 1, 0, 5, true, "B-200", 3000);
			TEST_ASSERT_MSG(t.ok, t.error.c_str());
			TEST_ASSERT_EQUALS(t.epoch, 6ull);
			TEST_ASSERT_EQUALS(t.before.host, std::string("A-100"));
			TEST_ASSERT_EQUALS(db.At(1, 0).host, std::string("B-200"));
			TEST_ASSERT(t.uid_era > 1765584000u - 1);
		}
		{ // live and the take needs it passed: no takeover, nothing written
			FakeOwnerDb db;
			db.At(1, 0) = {5, "A-100", 1, db.now + 2000};
			const auto t = zo::TakeOver(db, 1, 0, 5, true, "B-200", 3000);
			TEST_ASSERT(!t.ok);
			TEST_ASSERT_EQUALS(db.At(1, 0).epoch, 5ull);
			TEST_ASSERT_EQUALS(db.Count("UPDATE"), size_t(0));
		}
		{ // live, but its process exited: taken
			FakeOwnerDb db;
			db.At(1, 0) = {5, "A-100", 1, db.now + 2000};
			const auto t = zo::TakeOver(db, 1, 0, 5, false, "B-200", 3000);
			TEST_ASSERT_MSG(t.ok, t.error.c_str());
			TEST_ASSERT_EQUALS(db.At(1, 0).epoch, 6ull);
		}
		{ // the epoch moved
			FakeOwnerDb db;
			db.At(1, 0) = {6, "C-300", 1, db.now - 10};
			const auto t = zo::TakeOver(db, 1, 0, 5, false, "B-200", 3000);
			TEST_ASSERT(!t.ok);
			TEST_ASSERT_EQUALS(db.At(1, 0).host, std::string("C-300"));
		}
		{ // no row
			FakeOwnerDb db;
			TEST_ASSERT(!zo::TakeOver(db, 1, 0, 5, false, "B-200", 3000).ok);
		}
		{ // the owner renewed between the read and the take: the conditional write changes nothing
			FakeOwnerDb db;
			db.At(1, 0) = {5, "A-100", 1, db.now - 10};
			db.before = [&db](const std::string &q) {
				if (q.rfind("UPDATE", 0) == 0) {
					db.At(1, 0).lease_until = db.now + 3000;
				}
			};
			const auto t = zo::TakeOver(db, 1, 0, 5, true, "B-200", 3000);
			TEST_ASSERT(!t.ok);
			TEST_ASSERT_EQUALS(db.At(1, 0).epoch, 5ull);
			TEST_ASSERT_EQUALS(db.At(1, 0).host, std::string("A-100"));
		}
	}

	void LeaseMoveTest()
	{
		namespace hl = hs::lease;
		hl::MemoryStore s;
		auto add = [&](uint32_t cid, uint32_t zone, const std::string &holder, uint64_t epoch, uint8_t state) {
			hl::MemoryStore::Row r;
			r.state        = state;
			r.holder_id    = holder;
			r.holder_epoch = epoch;
			r.lease_token  = 1000 + cid;
			r.zone_id      = zone;
			s.rows[cid]    = r;
		};
		add(1, 1, "zone-a-100-x", 3, hl::kStateHeld);
		add(2, 1, "zone-a-100-x", 3, hl::kStateHeld);
		add(3, 1, "zone-b-200-y", 7, hl::kStateHeld); // already the new holder's
		add(4, 2, "zone-a-100-x", 3, hl::kStateHeld); // another zone
		add(5, 1, "", 0, hl::kStateTransit);          // a transit row is not held
		const hl::Holder to{"zone-b-200-y", 7};
		uint32_t moved = 0;
		const auto held = s.TakeoverLeases(1, 0, to, moved);
		TEST_ASSERT(held.has_value());
		TEST_ASSERT_EQUALS(moved, 2u);
		TEST_ASSERT_EQUALS(held->size(), size_t(3));
		TEST_ASSERT_EQUALS(s.rows[1].holder_id, to.holder_id);
		TEST_ASSERT_EQUALS(s.rows[2].holder_epoch, 7ull);
		TEST_ASSERT_EQUALS(s.rows[4].holder_id, std::string("zone-a-100-x"));
		TEST_ASSERT_EQUALS(s.rows[5].holder_id, std::string(""));
		// again: nothing to move
		TEST_ASSERT(s.TakeoverLeases(1, 0, to, moved).has_value());
		TEST_ASSERT_EQUALS(moved, 0u);
		s.fail = true;
		TEST_ASSERT(!s.TakeoverLeases(1, 0, to, moved).has_value());
		// the SQL: every held row of the zone that `to` does not hold; the seqs read for the copy-or-DB choice
		const std::string sql = hl::TakeoverMoveSql(1, 0, "zone-b-200-y", 7);
		TEST_ASSERT(sql.find("WHERE `zone_id` = 1 AND `instance_id` = 0") != std::string::npos);
		TEST_ASSERT(sql.find("NOT (`holder_id` = 'zone-b-200-y' AND `holder_epoch` = 7)") != std::string::npos);
		TEST_ASSERT(sql.find("`state` = " + std::to_string(hl::kStateHeld)) != std::string::npos);
		const std::string seqs = hl::HeldSaveSeqsSql(1, 0);
		TEST_ASSERT(seqs.rfind("SELECT `character_id`, `save_seq` FROM `hs_character_online`", 0) == 0);
	}

	void SaveSeqRuleTest()
	{
		namespace zs = hs::zone_state;
		zs::PlayerRecord r;
		r.character_id = 9;
		TEST_ASSERT(zs::TakeoverUsesRecord(r, 4) == zs::TakeoverRecordUse::kNoSeqs);
		r.seqs_known = true;
		r.save_seq   = 4;
		TEST_ASSERT(zs::TakeoverUsesRecord(r, std::nullopt) == zs::TakeoverRecordUse::kNoLease);
		TEST_ASSERT(zs::TakeoverUsesRecord(r, 4) == zs::TakeoverRecordUse::kUse);
		TEST_ASSERT(zs::TakeoverUsesRecord(r, 5) == zs::TakeoverRecordUse::kSeqsDiffer); // the DB saved since
		TEST_ASSERT(zs::TakeoverUsesRecord(r, 3) == zs::TakeoverRecordUse::kSeqsDiffer);
		TEST_ASSERT_EQUALS(std::string(zs::TakeoverRecordUseName(zs::TakeoverRecordUse::kUse)),
			std::string("copy (save_seq equal)"));
		// the record carries both (players 1.1)
		// (the round trip is ZoneStatePlayerTest's: its sample carries both)
		std::string      error;
		const zs::Fields f = zs::EncodePlayer(r);
		zs::FieldView    v;
		TEST_ASSERT_MSG(v.Parse(f.bytes(), error), error.c_str());
		TEST_ASSERT_EQUALS(v.U(zs::kTagPlayerSaveSeq), 4ull);
		TEST_ASSERT(v.B(zs::kTagPlayerSeqsKnown));
		// a takeover cancels trades and offers; a move keeps the trade
		zs::TradeRecord t, out;
		t.a_character_id = 1;
		t.b_character_id = 2;
		TEST_ASSERT(!zs::TradeAfterLoad(zs::LoadKind::kTakeover, t, out));
		TEST_ASSERT(zs::TradeAfterLoad(zs::LoadKind::kMove, t, out));
		zs::PlayerRecord offer;
		offer.guild_invitation = true;
		std::vector<std::string> cancelled;
		TEST_ASSERT(!zs::OffersAfterLoad(zs::LoadKind::kTakeover, offer, cancelled).guild_invitation);
		TEST_ASSERT_EQUALS(cancelled.size(), size_t(1));
	}

	void OwnSpawnTest()
	{
		namespace hr = hs::resume;
		const uint32 all = hr::ResyncScopeFor(HAILSTONE_RESYNC_REASON_FAILOVER);
		TEST_ASSERT(!hr::ResyncCarriesOwnSpawn(0, all));
		TEST_ASSERT(!hr::ResyncCarriesOwnSpawn(HAILSTONE_RESUME_ACCEPTED_FAILOVER, all));
		TEST_ASSERT(!hr::ResyncCarriesOwnSpawn(HAILSTONE_RESUME_ACCEPTED_SAME_HOST, all));
		TEST_ASSERT(hr::ResyncCarriesOwnSpawn(HAILSTONE_RESUME_ACCEPTED_FRESH, all));
		TEST_ASSERT(hr::ResyncCarriesOwnSpawn(HAILSTONE_RESUME_ACCEPTED_PLACED, all));
		TEST_ASSERT(hr::ResyncCarriesOwnSpawn(HAILSTONE_RESUME_ACCEPTED_FAILOVER | HAILSTONE_RESUME_ACCEPTED_FRESH, all));
		// only with the spawns scope
		TEST_ASSERT(!hr::ResyncCarriesOwnSpawn(HAILSTONE_RESUME_ACCEPTED_FRESH, all & ~HAILSTONE_RESYNC_SCOPE_SPAWNS));
		// the bracket counts it once and hashes it once (End adds the own id, which Record already holds)
		hr::ResyncBracket with(5, all, HAILSTONE_RESYNC_REASON_FAILOVER);
		with.Begin(2);
		with.Record(42); // the own spawn
		with.Record(7);
		with.End(42);
		hr::ResyncBracket without(5, all, HAILSTONE_RESYNC_REASON_FAILOVER);
		without.Begin(1);
		without.Record(7);
		without.End(42);
		TEST_ASSERT_EQUALS(with.SpawnsSent(), 2u);
		TEST_ASSERT_EQUALS(with.IdHash(), without.IdHash());
	}
};
