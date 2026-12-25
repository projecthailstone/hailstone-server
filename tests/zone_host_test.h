#pragma once
// Slice H5-5a (docs/server/zone-hosts.md 4.2-4.4, 4.9, 7.3): the zone host process. Its command line (`zonehost
// --host NAME --ports LOW-HIGH [--zones ...] [--control FIFO]`), the zone_host block of hailstorm.json, the port block
// (the first port is the resume endpoint's, each zone the lowest free one above it), the control FIFO's commands, and
// the local driver: several zone threads at once, each on its own port and watchdog watch, stopped and started while
// the others run, a boot failure that frees its slot, starts refused when full or shutting down, and 50 boot/stop
// cycles of one zone that leave no port, watch or slot behind and grow RSS by less than 20 MB. The zone bodies here are
// stand-ins (the zone loop's tick boundary without a zone): the real zone part is the live test's (h5_5a.sh). Run
// under TSan by utils/scripts/hs_tsan_tests.sh.

#include "cppunit/cpptest.h"
#include "common/hs_zone_watch.h"
#include "zone/zone_host.h"
#include "zone/zone_thread.h"
#include "zone/zone_thread_runner.h"

#include "common/json/json.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef __linux__
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zone_host_test {

using hs::zonehost::Driver;
using hs::zonehost::PortPool;
using hs::zonehost::ZoneReport;
using hs::zonehost::ZoneSpec;
using hs::zone_thread::ReportKind;
using hs::zone_thread::StopKind;

// what the stand-in zones did, per zone name (each zone thread writes its own entry's atomics)
struct Seen {
	std::mutex                                           mutex;
	std::map<std::string, std::shared_ptr<std::atomic<uint64_t>>> ticks;
	std::map<std::string, uint16_t>                      ports;

	std::shared_ptr<std::atomic<uint64_t>> Ticks(const std::string &zone)
	{
		std::lock_guard<std::mutex> lock(mutex);
		auto                       &t = ticks[zone];
		if (!t) {
			t = std::make_shared<std::atomic<uint64_t>>(0);
		}
		return t;
	}
	uint64_t TickCount(const std::string &zone) { return Ticks(zone)->load(); }
};

// A stand-in for the zone part: reports started with its port, then ticks (the tick boundary runs the host's
// commands) until a stop. A zone named "bad" fails at boot with exit code 3.
inline int StandInZone(Seen &seen, const ZoneSpec &spec, uint16_t port, hs::watchdog::ZoneWatch *watch)
{
	if (spec.name == "bad") {
		return 3;
	}
	hs::zone_thread::Mark();
	hs::watchdog::Bind(watch);
	{
		std::lock_guard<std::mutex> lock(seen.mutex);
		seen.ports[spec.Text()] = port;
	}
	auto ticks = seen.Ticks(spec.Text());
	hs::zone_thread::Self()->ReportStarted(port, spec.name);
	for (;;) {
		hs::watchdog::TickScope tick;
		hs::zone_thread::BeginTick();
		if (hs::zone_thread::EndingWith() != StopKind::None) {
			hs::zone_thread::NoteEndKind(hs::zone_thread::EndingWith());
			break;
		}
		ticks->fetch_add(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	hs::watchdog::Bind(nullptr);
	hs::zone_thread::Mark(false);
	return 0;
}

// The reports the driver handed on, in order
struct Reports {
	std::vector<ZoneReport> all;
	size_t Count(ReportKind kind, const std::string &zone = "") const
	{
		size_t n = 0;
		for (const auto &r : all) {
			if (r.report.kind == kind && (zone.empty() || r.spec.Text() == zone)) {
				++n;
			}
		}
		return n;
	}
	const ZoneReport *Last(ReportKind kind, const std::string &zone) const
	{
		for (auto it = all.rbegin(); it != all.rend(); ++it) {
			if (it->report.kind == kind && it->spec.Text() == zone) {
				return &*it;
			}
		}
		return nullptr;
	}
};

// Pumps the driver until done() or 10 s
inline bool PumpUntil(Driver &d, const std::function<bool()> &done)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!done()) {
		if (std::chrono::steady_clock::now() > until) {
			return false;
		}
		d.Pump(std::chrono::milliseconds(20));
	}
	return true;
}

inline uint16_t PortOf(Driver &d, const std::string &zone)
{
	for (const auto &z : d.Zones()) {
		if (z.spec.Text() == zone) {
			return z.port;
		}
	}
	return 0;
}

inline long RssKb()
{
#ifdef __linux__
	std::ifstream f("/proc/self/status");
	std::string   line;
	while (std::getline(f, line)) {
		if (line.rfind("VmRSS:", 0) == 0) {
			return std::strtol(line.c_str() + 6, nullptr, 10);
		}
	}
#endif
	return -1;
}

struct Argv {
	std::vector<std::string> args;
	std::vector<char *>      ptrs;
	explicit Argv(std::vector<std::string> a) : args(std::move(a))
	{
		for (auto &s : args) {
			ptrs.push_back(s.data());
		}
		ptrs.push_back(nullptr);
	}
	int    argc() const { return static_cast<int>(args.size()); }
	char **argv() { return ptrs.data(); }
};

} // namespace zone_host_test

class ZoneHostTest : public Test::Suite {
public:
	ZoneHostTest()
	{
		TEST_ADD(ZoneHostTest::CommandLineTest);
		TEST_ADD(ZoneHostTest::ZoneSpecTest);
		TEST_ADD(ZoneHostTest::SettingsTest);
		TEST_ADD(ZoneHostTest::PortPoolTest);
		TEST_ADD(ZoneHostTest::ControlLineTest);
		TEST_ADD(ZoneHostTest::ControlChannelTest);
		TEST_ADD(ZoneHostTest::ThreeZonesStopStartTest);
		TEST_ADD(ZoneHostTest::PortBlockFullTest);
		TEST_ADD(ZoneHostTest::BootFailureFreesSlotTest);
		TEST_ADD(ZoneHostTest::RefusedStopKeepsZoneTest);
		TEST_ADD(ZoneHostTest::ShutdownEndsEveryZoneTest);
		TEST_ADD(ZoneHostTest::FiftyCyclesTest);
	}

private:
	void CommandLineTest()
	{
		using namespace zone_host_test;
		using namespace hs::zonehost;
		{
			Argv a({"/server/bin/zone", "qeynos2"});
			TEST_ASSERT(!IsHostCommandLine(a.argc(), a.argv())); // single-zone mode
		}
		{
			Argv a({"/server/bin/zone", "--host", "1", "--ports", "7050-7074"});
			TEST_ASSERT(IsHostCommandLine(a.argc(), a.argv()));
			Options     o;
			std::string error;
			TEST_ASSERT(ParseOptions(a.argc(), a.argv(), o, &error));
			TEST_ASSERT_EQUALS(o.host, std::string("1"));
			TEST_ASSERT_EQUALS(o.port_low, 7050);
			TEST_ASSERT_EQUALS(o.port_high, 7074);
			TEST_ASSERT(o.zones.empty());
			TEST_ASSERT(o.control.empty());
		}
		{
			Argv a({"zonehost", "--host=t1", "--ports=7050-7074", "--zones", "qeynos2,Qeynos,freporte@5,", "--control",
			        "/tmp/h.ctl"});
			TEST_ASSERT(IsHostCommandLine(a.argc(), a.argv()));
			Options o;
			TEST_ASSERT(ParseOptions(a.argc(), a.argv(), o));
			TEST_ASSERT_EQUALS(o.host, std::string("t1"));
			TEST_ASSERT_EQUALS(o.zones.size(), 3u);
			TEST_ASSERT_EQUALS(o.zones[1].name, std::string("qeynos")); // lower case
			TEST_ASSERT_EQUALS(o.zones[2].Text(), std::string("freporte@5"));
			TEST_ASSERT_EQUALS(o.control, std::string("/tmp/h.ctl"));
		}
		{
			Argv windows({R"(C:\server\bin\zonehost.exe)"});
			TEST_ASSERT(IsHostCommandLine(windows.argc(), windows.argv()));
			Argv a({"/server/bin/zonehost"}); // started as zonehost: host mode, so a missing --host is an error
			TEST_ASSERT(IsHostCommandLine(a.argc(), a.argv()));
			Options     o;
			std::string error;
			TEST_ASSERT(!ParseOptions(a.argc(), a.argv(), o, &error));
			TEST_ASSERT(error.find("--host") != std::string::npos);
		}
		auto refused = [](std::vector<std::string> args, const char *expect) {
			Argv        a(std::move(args));
			Options     o;
			std::string error;
			const bool  ok = ParseOptions(a.argc(), a.argv(), o, &error);
			return !ok && error.find(expect) != std::string::npos;
		};
		TEST_ASSERT(refused({"zone", "--host", "1"}, "--ports"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050"}, "LOW-HIGH"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050-7050"}, "at least one zone port"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7074-7050"}, "at least one zone port"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "0-10"}, "LOW-HIGH"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050-70000"}, "LOW-HIGH"));
		TEST_ASSERT(refused({"zone", "--host", "a b", "--ports", "7050-7074"}, "--host"));
		TEST_ASSERT(refused({"zone", "--host", "this-name-is-far-too-long-for-a-host", "--ports", "7050-7074"}, "--host"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050-7074", "--zones", "qcat,qcat"}, "twice"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050-7074", "--zones", "q-cat"}, "bad zone name"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050-7074", "qeynos2"}, "unknown argument"));
		TEST_ASSERT(refused({"zone", "--host", "1", "--ports", "7050-7074", "--control"}, "--control"));
	}

	void ZoneSpecTest()
	{
		using namespace hs::zonehost;
		ZoneSpec s;
		TEST_ASSERT(ParseZoneSpec("qeynos2", s));
		TEST_ASSERT_EQUALS(s.Text(), std::string("qeynos2"));
		TEST_ASSERT_EQUALS(s.instance, 0u);
		TEST_ASSERT(ParseZoneSpec(" Freporte@12 ", s));
		TEST_ASSERT_EQUALS(s.name, std::string("freporte"));
		TEST_ASSERT_EQUALS(s.instance, 12u);
		TEST_ASSERT(!ParseZoneSpec("", s));
		TEST_ASSERT(!ParseZoneSpec("qcat@", s));
		TEST_ASSERT(!ParseZoneSpec("qcat@x", s));
		TEST_ASSERT(!ParseZoneSpec("qcat:7000", s));
		TEST_ASSERT(!ParseZoneSpec("../etc", s));
	}

	void SettingsTest()
	{
		using namespace hs::zonehost;
		Json::Value none;
		auto        s = ParseSettings(none, none, "1");
		TEST_ASSERT_EQUALS(s.max_zones, 20u);
		TEST_ASSERT_EQUALS(s.max_pause_ms, 750u);
		TEST_ASSERT(s.address.empty());

		Json::Value defaults;
		defaults["max_zones"]           = 3;
		defaults["max_pause_ms"]        = 500;
		defaults["stuck_alert_seconds"] = 10; // the watchdog's, not read here
		Json::Value hosts;
		hosts["1"]["address"]       = "192.0.2.10";
		hosts["1"]["local_address"] = "10.0.0.5";
		hosts["1"]["machine"]       = "m1";
		hosts["2"]["address"]       = "elsewhere";
		std::vector<std::string> problems;
		s = ParseSettings(defaults, hosts, "1", &problems);
		TEST_ASSERT(problems.empty());
		TEST_ASSERT_EQUALS(s.max_zones, 3u);
		TEST_ASSERT_EQUALS(s.max_pause_ms, 500u);
		TEST_ASSERT_EQUALS(s.address, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(s.local_address, std::string("10.0.0.5"));
		TEST_ASSERT_EQUALS(s.machine, std::string("m1"));
		s = ParseSettings(defaults, hosts, "3", &problems); // no entry: no address
		TEST_ASSERT(s.address.empty());

		Json::Value bad;
		bad["max_zones"]    = 0;
		bad["max_pause_ms"] = "fast";
		Json::Value bad_hosts;
		bad_hosts["1"]["address"] = 5;
		problems.clear();
		s = ParseSettings(bad, bad_hosts, "1", &problems);
		TEST_ASSERT_EQUALS(s.max_zones, 20u);
		TEST_ASSERT_EQUALS(s.max_pause_ms, 750u);
		TEST_ASSERT(s.address.empty());
		TEST_ASSERT_EQUALS(problems.size(), 3u);
	}

	void PortPoolTest()
	{
		hs::zonehost::PortPool p(7050, 7053);
		TEST_ASSERT_EQUALS(p.ResumePort(), 7050);
		TEST_ASSERT_EQUALS(p.ZonePorts(), 3u);
		TEST_ASSERT_EQUALS(p.Take(), 7051); // never the resume port
		TEST_ASSERT_EQUALS(p.Take(), 7052);
		TEST_ASSERT_EQUALS(p.Take(), 7053);
		TEST_ASSERT_EQUALS(p.Take(), 0); // full
		TEST_ASSERT_EQUALS(p.InUse(), 3u);
		TEST_ASSERT(p.Give(7052));
		TEST_ASSERT(!p.Give(7052)); // not taken
		TEST_ASSERT(!p.Give(7050)); // the resume port is never a zone's
		TEST_ASSERT(!p.Give(7054)); // not the block's
		TEST_ASSERT_EQUALS(p.Take(), 7052); // the lowest free
		hs::zonehost::PortPool one(7050, 7050);
		TEST_ASSERT_EQUALS(one.ZonePorts(), 0u);
		TEST_ASSERT_EQUALS(one.Take(), 0);
	}

	void ControlLineTest()
	{
		using namespace hs::zonehost;
		ControlCommand c;
		std::string    error;
		TEST_ASSERT(ParseControlLine("start qeynos", c, &error));
		TEST_ASSERT(c.verb == ControlVerb::Start);
		TEST_ASSERT_EQUALS(c.zone.Text(), std::string("qeynos"));
		TEST_ASSERT(ParseControlLine("  stop qcat@2  ", c, &error));
		TEST_ASSERT(c.verb == ControlVerb::Stop);
		TEST_ASSERT(c.stop == hs::zone_thread::StopKind::Shutdown); // the default saves the players
		TEST_ASSERT_EQUALS(c.zone.instance, 2u);
		TEST_ASSERT(ParseControlLine("stop qcat abandon", c, &error));
		TEST_ASSERT(c.stop == hs::zone_thread::StopKind::Abandon);
		TEST_ASSERT(ParseControlLine("stop qcat idle", c, &error));
		TEST_ASSERT(c.stop == hs::zone_thread::StopKind::Idle);
		TEST_ASSERT(ParseControlLine("list", c, &error));
		TEST_ASSERT(c.verb == ControlVerb::List);
		TEST_ASSERT(ParseControlLine("shutdown", c, &error));
		TEST_ASSERT(c.verb == ControlVerb::Shutdown);
		// not commands: no error
		TEST_ASSERT(!ParseControlLine("", c, &error));
		TEST_ASSERT(error.empty());
		TEST_ASSERT(!ParseControlLine("# a note", c, &error));
		TEST_ASSERT(error.empty());
		// bad commands: an error
		TEST_ASSERT(!ParseControlLine("reboot", c, &error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT(!ParseControlLine("start", c, &error));
		TEST_ASSERT(!ParseControlLine("start qcat extra", c, &error));
		TEST_ASSERT(!ParseControlLine("stop qcat now", c, &error));
		TEST_ASSERT(!ParseControlLine("stop qcat none", c, &error));
		TEST_ASSERT(!ParseControlLine("list all", c, &error));
		// H5-9a: the heap's numbers, with a trim first when asked
		TEST_ASSERT(ParseControlLine("mem", c, &error));
		TEST_ASSERT(c.verb == ControlVerb::Mem);
		TEST_ASSERT(!c.trim);
		TEST_ASSERT(ParseControlLine("mem trim", c, &error));
		TEST_ASSERT(c.verb == ControlVerb::Mem);
		TEST_ASSERT(c.trim);
		TEST_ASSERT(!ParseControlLine("mem now", c, &error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT(!ParseControlLine("mem trim twice", c, &error));
	}

	void ControlChannelTest()
	{
#ifdef __linux__
		const std::string path = "/tmp/hs_zone_host_test_" + std::to_string(getpid()) + ".ctl";
		unlink(path.c_str());
		{
			hs::zonehost::ControlChannel ch;
			std::string                  error;
			TEST_ASSERT(ch.Open(path, &error));
			struct stat st {};
			TEST_ASSERT(stat(path.c_str(), &st) == 0 && S_ISFIFO(st.st_mode));
			TEST_ASSERT(ch.ReadLines().empty());

			auto write_and_close = [&path](const std::string &text) {
				const int fd = open(path.c_str(), O_WRONLY | O_NONBLOCK);
				if (fd < 0) {
					return false;
				}
				const bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
				close(fd);
				return ok;
			};
			TEST_ASSERT(write_and_close("start qeynos\nsto"));
			auto lines = ch.ReadLines();
			TEST_ASSERT_EQUALS(lines.size(), 1u);
			TEST_ASSERT_EQUALS(lines[0], std::string("start qeynos"));
			// the writer closed: the reads go on (the host's own writer), the partial line waits for its end
			TEST_ASSERT(write_and_close("p qcat idle\nlist\n"));
			lines = ch.ReadLines();
			TEST_ASSERT_EQUALS(lines.size(), 2u);
			TEST_ASSERT_EQUALS(lines[0], std::string("stop qcat idle"));
			TEST_ASSERT_EQUALS(lines[1], std::string("list"));
			TEST_ASSERT(ch.ReadLines().empty());
		}
		struct stat st {};
		TEST_ASSERT(stat(path.c_str(), &st) != 0); // made by Open, removed at Close

		// a path that is not a FIFO is refused and left alone
		const std::string file = path + ".file";
		{
			std::ofstream f(file);
			f << "x";
		}
		hs::zonehost::ControlChannel ch;
		std::string                  error;
		TEST_ASSERT(!ch.Open(file, &error));
		TEST_ASSERT(error.find("not a FIFO") != std::string::npos);
		TEST_ASSERT(stat(file.c_str(), &st) == 0);
		unlink(file.c_str());
#endif
	}

	void ThreeZonesStopStartTest()
	{
		using namespace zone_host_test;
		Seen                   seen;
		Reports                reports;
		hs::watchdog::Watchdog watchdog({}, nullptr, [](const hs::watchdog::Event &) {});
		Driver d(
			"t1", PortPool(7050, 7074), 3,
			[&seen](const ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) { return StandInZone(seen, s, p, w); },
			&watchdog
		);
		d.SetOnReport([&reports](const ZoneReport &r) { reports.all.push_back(r); });
		TEST_ASSERT_EQUALS(d.LauncherName(), std::string("host:t1"));

		std::string why;
		for (const char *z : {"qeynos2", "qeynos", "freporte"}) {
			ZoneSpec s;
			hs::zonehost::ParseZoneSpec(z, s);
			TEST_ASSERT(d.Start(s, &why));
		}
		TEST_ASSERT(PumpUntil(d, [&] { return reports.Count(ReportKind::Started) == 3; }));
		TEST_ASSERT_EQUALS(d.Count(), 3u);
		TEST_ASSERT_EQUALS(watchdog.Count(), 3u); // a watch per zone thread
		TEST_ASSERT_EQUALS(PortOf(d, "qeynos2"), 7051);
		TEST_ASSERT_EQUALS(PortOf(d, "qeynos"), 7052);
		TEST_ASSERT_EQUALS(PortOf(d, "freporte"), 7053);
		{
			std::lock_guard<std::mutex> lock(seen.mutex);
			TEST_ASSERT_EQUALS(seen.ports["qeynos"], 7052); // the zone part got the port the host gave it
		}
		for (const auto &z : d.Zones()) {
			TEST_ASSERT(z.state == hs::zonehost::ZoneState::Running);
		}
		TEST_ASSERT(d.StatusText().find("qeynos 0 7052 running qeynos") != std::string::npos);

		// full (max_zones 3), and a zone already running
		TEST_ASSERT(!d.Start(ZoneSpec{"qcat", 0}, &why));
		TEST_ASSERT(why.find("full") != std::string::npos);
		TEST_ASSERT(!d.Start(ZoneSpec{"qeynos", 0}, &why));
		TEST_ASSERT(why.find("already") != std::string::npos);
		TEST_ASSERT(!d.Stop(ZoneSpec{"qcat", 0}, StopKind::Shutdown, &why));

		// one zone stops while the others run on
		TEST_ASSERT(d.Stop(ZoneSpec{"qeynos", 0}, StopKind::Shutdown, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 2; }));
		const auto *stopped = reports.Last(ReportKind::Stopped, "qeynos");
		TEST_ASSERT(stopped != nullptr);
		TEST_ASSERT(stopped && stopped->report.stop == StopKind::Shutdown);
		TEST_ASSERT(stopped && stopped->report.code == 0);
		TEST_ASSERT(stopped && stopped->port == 7052);
		TEST_ASSERT_EQUALS(d.Ports().InUse(), 2u);
		TEST_ASSERT_EQUALS(watchdog.Count(), 2u);
		TEST_ASSERT(d.Find(ZoneSpec{"qeynos", 0}) == nullptr);
		const uint64_t q2 = seen.TickCount("qeynos2"), fp = seen.TickCount("freporte");
		const uint64_t q  = seen.TickCount("qeynos");
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		d.Pump(std::chrono::milliseconds(0));
		TEST_ASSERT(seen.TickCount("qeynos2") > q2); // the others tick on
		TEST_ASSERT(seen.TickCount("freporte") > fp);
		TEST_ASSERT_EQUALS(seen.TickCount("qeynos"), q); // the stopped one does not

		// and starts again, on the port it gave back
		TEST_ASSERT(d.Start(ZoneSpec{"qeynos", 0}, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return reports.Count(ReportKind::Started, "qeynos") == 2; }));
		TEST_ASSERT_EQUALS(PortOf(d, "qeynos"), 7052);
		TEST_ASSERT_EQUALS(d.Count(), 3u);
		TEST_ASSERT_EQUALS(watchdog.Count(), 3u);

		// an idle stop and an abandon (moved_out needs a hold: refused, the zone runs on)
		TEST_ASSERT(d.Stop(ZoneSpec{"freporte", 0}, StopKind::Idle, &why));
		TEST_ASSERT(d.Stop(ZoneSpec{"qeynos2", 0}, StopKind::Abandon, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 1; }));
		TEST_ASSERT(reports.Last(ReportKind::Stopped, "freporte")->report.stop == StopKind::Idle);
		TEST_ASSERT(reports.Last(ReportKind::Stopped, "qeynos2")->report.stop == StopKind::Abandon);
		TEST_ASSERT(d.Stop(ZoneSpec{"qeynos", 0}, StopKind::Shutdown, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 0; }));
		TEST_ASSERT_EQUALS(d.Ports().InUse(), 0u);
		TEST_ASSERT_EQUALS(watchdog.Count(), 0u);
		TEST_ASSERT_EQUALS(d.StartedCount(), 4u);
		TEST_ASSERT_EQUALS(d.EndedCount(), 4u);
		TEST_ASSERT_EQUALS(d.FailedCount(), 0u);
	}

	void PortBlockFullTest()
	{
		using namespace zone_host_test;
		Seen   seen;
		Driver d(
			"t1", PortPool(7050, 7052), 20,
			[&seen](const ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) { return StandInZone(seen, s, p, w); }
		);
		std::string why;
		TEST_ASSERT(d.Start(ZoneSpec{"a", 0}, &why));
		TEST_ASSERT(d.Start(ZoneSpec{"b", 0}, &why));
		TEST_ASSERT(!d.Start(ZoneSpec{"c", 0}, &why)); // two zone ports in the block
		TEST_ASSERT(why.find("no free port") != std::string::npos);
		TEST_ASSERT_EQUALS(d.Count(), 2u);
		TEST_ASSERT(d.Start(ZoneSpec{"a", 1}, &why) == false); // still full: another instance of a takes a port too
		d.Stop(ZoneSpec{"a", 0}, StopKind::Shutdown);
		d.Stop(ZoneSpec{"b", 0}, StopKind::Shutdown);
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 0; }));
	}

	void BootFailureFreesSlotTest()
	{
		using namespace zone_host_test;
		Seen                   seen;
		Reports                reports;
		hs::watchdog::Watchdog watchdog({}, nullptr, [](const hs::watchdog::Event &) {});
		Driver d(
			"t1", PortPool(7050, 7074), 20,
			[&seen](const ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) { return StandInZone(seen, s, p, w); },
			&watchdog
		);
		d.SetOnReport([&reports](const ZoneReport &r) { reports.all.push_back(r); });
		std::string why;
		TEST_ASSERT(d.Start(ZoneSpec{"good", 0}, &why));
		TEST_ASSERT(d.Start(ZoneSpec{"bad", 0}, &why)); // the thread starts; its zone part fails
		TEST_ASSERT(PumpUntil(d, [&] {
			return reports.Count(ReportKind::BootFailed, "bad") == 1 && reports.Count(ReportKind::Started, "good") == 1;
		}));
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 1; }));
		TEST_ASSERT_EQUALS(reports.Last(ReportKind::BootFailed, "bad")->report.code, 3);
		TEST_ASSERT_EQUALS(d.FailedCount(), 1u);
		TEST_ASSERT_EQUALS(d.Ports().InUse(), 1u);
		TEST_ASSERT_EQUALS(watchdog.Count(), 1u);
		TEST_ASSERT(d.Find(ZoneSpec{"good", 0}) != nullptr);
		// its port is free for the next zone
		TEST_ASSERT(d.Start(ZoneSpec{"next", 0}, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return reports.Count(ReportKind::Started, "next") == 1; }));
		TEST_ASSERT_EQUALS(PortOf(d, "next"), 7052);
		d.Stop(ZoneSpec{"good", 0}, StopKind::Shutdown);
		d.Stop(ZoneSpec{"next", 0}, StopKind::Shutdown);
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 0; }));
	}

	void RefusedStopKeepsZoneTest()
	{
		using namespace zone_host_test;
		Seen    seen;
		Reports reports;
		Driver  d(
			"t1", PortPool(7050, 7074), 20,
			[&seen](const ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) { return StandInZone(seen, s, p, w); }
		);
		d.SetOnReport([&reports](const ZoneReport &r) { reports.all.push_back(r); });
		std::string why;
		TEST_ASSERT(d.Start(ZoneSpec{"qcat", 0}, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return reports.Count(ReportKind::Started) == 1; }));
		// moved_out only ends a held zone: the zone refuses it and runs on
		TEST_ASSERT(d.Stop(ZoneSpec{"qcat", 0}, StopKind::MovedOut, &why));
		TEST_ASSERT(d.Zones()[0].state == hs::zonehost::ZoneState::Stopping);
		TEST_ASSERT(PumpUntil(d, [&] { return reports.Count(ReportKind::Done, "qcat") == 1; }));
		TEST_ASSERT(reports.Last(ReportKind::Done, "qcat")->report.code == hs::zone_thread::kCommandRefused);
		TEST_ASSERT(d.Zones()[0].state == hs::zonehost::ZoneState::Running);
		TEST_ASSERT_EQUALS(d.Count(), 1u);
		TEST_ASSERT(d.Stop(ZoneSpec{"qcat", 0}, StopKind::Shutdown, &why));
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 0; }));
	}

	void ShutdownEndsEveryZoneTest()
	{
		using namespace zone_host_test;
		Seen   seen;
		Driver d(
			"t1", PortPool(7050, 7074), 20,
			[&seen](const ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) { return StandInZone(seen, s, p, w); }
		);
		std::string why;
		for (const char *z : {"a", "b", "c"}) {
			TEST_ASSERT(d.Start(ZoneSpec{z, 0}, &why));
		}
		d.RefuseStarts();
		TEST_ASSERT(!d.Start(ZoneSpec{"d", 0}, &why));
		TEST_ASSERT(why.find("shutting down") != std::string::npos);
		for (const char *z : {"a", "b", "c"}) {
			TEST_ASSERT(d.Stop(ZoneSpec{z, 0}, StopKind::Shutdown, &why));
		}
		TEST_ASSERT(PumpUntil(d, [&] { return d.Count() == 0; }));
		TEST_ASSERT(d.StatusText().find("shutting_down") != std::string::npos);
	}

	void FiftyCyclesTest()
	{
		using namespace zone_host_test;
		Seen                   seen;
		Reports                reports;
		hs::watchdog::Watchdog watchdog({}, nullptr, [](const hs::watchdog::Event &) {});
		Driver d(
			"t1", PortPool(7050, 7074), 20,
			[&seen](const ZoneSpec &s, uint16_t p, hs::watchdog::ZoneWatch *w) { return StandInZone(seen, s, p, w); },
			&watchdog
		);
		size_t count = 0;
		d.SetOnReport([&count](const ZoneReport &) { ++count; });
		const long  before = zone_host_test::RssKb();
		std::string why;
		bool        ok = true;
		for (int i = 0; i < 50 && ok; ++i) {
			ok = d.Start(ZoneSpec{"qcat", 0}, &why) && PumpUntil(d, [&] { return d.Count() == 1 && d.Zones()[0].state ==
			                                                               hs::zonehost::ZoneState::Running; }) &&
			     PortOf(d, "qcat") == 7051 && d.Stop(ZoneSpec{"qcat", 0}, StopKind::Shutdown, &why) &&
			     PumpUntil(d, [&] { return d.Count() == 0; });
		}
		TEST_ASSERT(ok);
		const long after = zone_host_test::RssKb();
		TEST_ASSERT_EQUALS(d.StartedCount(), 50u);
		TEST_ASSERT_EQUALS(d.EndedCount(), 50u);
		TEST_ASSERT_EQUALS(d.Ports().InUse(), 0u);
		TEST_ASSERT_EQUALS(watchdog.Count(), 0u);
		TEST_ASSERT(count >= 150u); // started, done (the stop) and stopped per cycle
		if (before > 0 && after > 0) {
			TEST_ASSERT(after - before < 20 * 1024); // the driver's own growth over 50 cycles
		}
	}
};
