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
#include "zone/zone_host.h"

#include "common/json/json.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <sstream>
#include <utility>

// A sanitizer build (gcc: __SANITIZE_*__; clang: __has_feature) allocates through the sanitizer's own allocator, which
// glibc's mallinfo2 does not see (libasan intercepts only mallinfo, libtsan neither): its numbers would be glibc's
// own idle arena, so ReadHeapStats reports allocator=sanitizer and no heap numbers.
#if defined(__SANITIZE_ADDRESS__)
#define HS_HEAP_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HS_HEAP_ASAN 1
#endif
#endif
#if defined(HS_HEAP_ASAN) || defined(__SANITIZE_THREAD__)
#define HS_HEAP_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define HS_HEAP_SANITIZED 1
#endif
#endif

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#if defined(HS_HEAP_ASAN)
#include <sanitizer/common_interface_defs.h>
#endif
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace hs::zonehost {

namespace {

// process-wide (class H): written by the host part before any zone thread starts, read-only after
std::string g_advertised_address;
std::string g_advertised_local_address;

void SetError(std::string *error, std::string text)
{
	if (error) {
		*error = std::move(text);
	}
}

bool ParseUnsigned(std::string_view text, uint64_t max, uint64_t &out)
{
	if (text.empty() || text.size() > 10) {
		return false;
	}
	uint64_t v = 0;
	for (char c : text) {
		if (c < '0' || c > '9') {
			return false;
		}
		v = v * 10 + static_cast<uint64_t>(c - '0');
	}
	if (v > max) {
		return false;
	}
	out = v;
	return true;
}

std::string_view Trim(std::string_view s)
{
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
		s.remove_prefix(1);
	}
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
		s.remove_suffix(1);
	}
	return s;
}

std::vector<std::string_view> Words(std::string_view s)
{
	std::vector<std::string_view> out;
	s = Trim(s);
	while (!s.empty()) {
		size_t end = 0;
		while (end < s.size() && !std::isspace(static_cast<unsigned char>(s[end]))) {
			++end;
		}
		out.push_back(s.substr(0, end));
		s = Trim(s.substr(end));
	}
	return out;
}

bool ValidZoneName(std::string_view name)
{
	if (name.empty() || name.size() > 31) { // a zone short name: zone.short_name is varchar(32)
		return false;
	}
	return std::all_of(name.begin(), name.end(), [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
	});
}

std::string BaseName(const char *path)
{
	if (!path) {
		return {};
	}
	std::string p(path);
	const auto  slash = p.find_last_of("/\\");
	return slash == std::string::npos ? p : p.substr(slash + 1);
}

// "--name value" or "--name=value" at argv[i]; advances i past the value
bool TakeValue(int argc, char **argv, int &i, const char *name, std::string &value)
{
	const std::string arg(argv[i]);
	const std::string flag = std::string("--") + name;
	if (arg == flag) {
		if (i + 1 >= argc) {
			value.clear();
			return true; // present, no value: the caller reports it
		}
		value = argv[++i];
		return true;
	}
	if (arg.rfind(flag + "=", 0) == 0) {
		value = arg.substr(flag.size() + 1);
		return true;
	}
	return false;
}

} // namespace

// --- ZoneSpec ---

std::string ZoneSpec::Text() const
{
	return instance ? name + "@" + std::to_string(instance) : name;
}

bool ParseZoneSpec(std::string_view text, ZoneSpec &out, std::string *error)
{
	text = Trim(text);
	ZoneSpec   s;
	const auto at = text.find('@');
	const auto nm = text.substr(0, at);
	if (!ValidZoneName(nm)) {
		SetError(error, "bad zone name [" + std::string(text) + "] (a short name, letters, digits and _)");
		return false;
	}
	s.name = std::string(nm);
	std::transform(s.name.begin(), s.name.end(), s.name.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	if (at != std::string_view::npos) {
		uint64_t inst = 0;
		if (!ParseUnsigned(text.substr(at + 1), 0xffffffffull, inst)) {
			SetError(error, "bad instance in [" + std::string(text) + "] (zone@instance, a number)");
			return false;
		}
		s.instance = static_cast<uint32_t>(inst);
	}
	out = std::move(s);
	return true;
}

// --- the command line ---

bool ValidHostName(std::string_view name)
{
	if (name.empty() || name.size() > kMaxHostNameLength) {
		return false;
	}
	return std::all_of(name.begin(), name.end(), [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
	});
}

bool IsHostCommandLine(int argc, char **argv)
{
	const auto exe = argc >= 1 && argv ? BaseName(argv[0]) : std::string{};
	if (exe == "zonehost" || exe == "zonehost.exe") {
		return true;
	}
	for (int i = 1; i < argc; ++i) {
		const std::string a(argv[i] ? argv[i] : "");
		if (a == "--host" || a.rfind("--host=", 0) == 0) {
			return true;
		}
	}
	return false;
}

std::string Usage()
{
	return "usage: zonehost --host NAME --ports LOW-HIGH [--zones ZONE[@INSTANCE],...] [--control FIFO] [--no-world]\n"
	       "                [--no-control-link] [--like NAME2]\n"
	       "  NAME   the host's name (letters, digits, _ and -, at most 24); world lists its zones as launcher host:NAME\n"
	       "  --like NAME2  the settings of zone_host.hosts.NAME2 instead of zone_host.hosts.NAME (a rolling restart's\n"
	       "              new host takes those of the host it replaces)\n"
	       "  LOW-HIGH  the host's port block: LOW is the resume endpoint's, LOW+1..HIGH the zones' (one each)\n"
	       "  --zones   zones to start now (static zones; world boots others into the host through its ZoneHost link)\n"
	       "  --control a FIFO for later commands: start ZONE | stop ZONE [shutdown|idle|abandon] | list | shutdown\n"
	       "  --no-world  no ZoneHost link to world: only --zones and the FIFO start zones, and the host ends when no\n"
	       "              zone is left, it has no FIFO and no hs-control has connected on its link\n"
	       "  --no-control-link  no ZoneHost link to hs-control (zone_host.defaults.control, default 127.0.0.1:3011)\n";
}

bool ParseOptions(int argc, char **argv, Options &out, std::string *error)
{
	Options o;
	bool    have_ports = false;
	for (int i = 1; i < argc; ++i) {
		std::string value;
		if (TakeValue(argc, argv, i, "host", value)) {
			if (!ValidHostName(value)) {
				SetError(error, "--host needs a name (letters, digits, _ and -, at most 24), got [" + value + "]");
				return false;
			}
			o.host = value;
		}
		else if (TakeValue(argc, argv, i, "like", value)) {
			if (!ValidHostName(value)) {
				SetError(error, "--like needs a host name (letters, digits, _ and -, at most 24), got [" + value + "]");
				return false;
			}
			o.like = value;
		}
		else if (TakeValue(argc, argv, i, "ports", value)) {
			const auto dash = value.find('-');
			uint64_t   low = 0, high = 0;
			if (dash == std::string::npos || !ParseUnsigned(std::string_view(value).substr(0, dash), 65535, low) ||
			    !ParseUnsigned(std::string_view(value).substr(dash + 1), 65535, high) || low == 0) {
				SetError(error, "--ports needs LOW-HIGH (1-65535), got [" + value + "]");
				return false;
			}
			if (high <= low) {
				SetError(error, "--ports " + value + ": the block needs the resume port and at least one zone port");
				return false;
			}
			o.port_low  = static_cast<uint16_t>(low);
			o.port_high = static_cast<uint16_t>(high);
			have_ports  = true;
		}
		else if (TakeValue(argc, argv, i, "zones", value)) {
			std::stringstream ss(value);
			std::string       item;
			while (std::getline(ss, item, ',')) {
				if (Trim(item).empty()) {
					continue;
				}
				ZoneSpec    spec;
				std::string why;
				if (!ParseZoneSpec(item, spec, &why)) {
					SetError(error, "--zones: " + why);
					return false;
				}
				if (std::find(o.zones.begin(), o.zones.end(), spec) != o.zones.end()) {
					SetError(error, "--zones names " + spec.Text() + " twice");
					return false;
				}
				o.zones.push_back(std::move(spec));
			}
		}
		else if (std::string_view(argv[i]) == "--no-world") {
			o.world_link = false;
		}
		else if (std::string_view(argv[i]) == "--no-control-link") {
			o.control_link = false;
		}
		else if (TakeValue(argc, argv, i, "control", value)) {
			if (value.empty()) {
				SetError(error, "--control needs a path");
				return false;
			}
			o.control = value;
		}
		else {
			SetError(error, std::string("unknown argument [") + argv[i] + "]");
			return false;
		}
	}
	if (o.host.empty()) {
		SetError(error, "--host NAME is required");
		return false;
	}
	if (!have_ports) {
		SetError(error, "--ports LOW-HIGH is required");
		return false;
	}
	out = std::move(o);
	return true;
}

// --- settings ---

Settings ParseSettings(const Json::Value &defaults, const Json::Value &hosts, const std::string &host,
                       std::vector<std::string> *problems)
{
	Settings s;
	auto     read = [&](const char *key, uint32_t min, uint32_t max, uint32_t &target) {
		if (!defaults.isObject() || !defaults.isMember(key)) {
			return;
		}
		const auto &v = defaults[key];
		if (v.isIntegral() && v.asLargestInt() >= min && v.asLargestInt() <= max) {
			target = static_cast<uint32_t>(v.asLargestInt());
			return;
		}
		if (problems) {
			problems->push_back("zone_host.defaults." + std::string(key) + " must be a whole number from " +
			                    std::to_string(min) + " to " + std::to_string(max) + ": the default " +
			                    std::to_string(target) + " is used");
		}
	};
	read("max_zones", 1, 1000, s.max_zones);
	read("max_pause_ms", 1, 60000, s.max_pause_ms);
	read("max_busy_zones", 0, 1000, s.max_busy_zones);
	read("drain_deadline_seconds", 1, 86400, s.drain_deadline_s);
	// hs-control's ZoneHost listener (zone-hosts.md 6.1, 7.3; H5-6): "host:port", "" for none
	if (defaults.isObject() && defaults.isMember("control")) {
		const auto &v = defaults["control"];
		std::string host, why;
		uint16_t    port = 0;
		if (v.isString() && (v.asString().empty() || ParseControlAddress(v.asString(), host, port, &why))) {
			s.control = v.asString();
		}
		else if (problems) {
			problems->push_back("zone_host.defaults.control must be \"host:port\" or \"\"" +
			                    (why.empty() ? std::string() : " (" + why + ")") + ": the default " + s.control +
			                    " is used");
		}
	}

	if (hosts.isObject() && hosts.isMember(host)) {
		const auto &h = hosts[host];
		if (!h.isObject()) {
			if (problems) {
				problems->push_back("zone_host.hosts." + host + " is not an object: ignored");
			}
			return s;
		}
		auto text = [&](const char *key, std::string &target) {
			if (!h.isMember(key)) {
				return;
			}
			if (h[key].isString()) {
				target = h[key].asString();
			}
			else if (problems) {
				problems->push_back("zone_host.hosts." + host + "." + key + " is not a string: ignored");
			}
		};
		text("address", s.address);
		text("local_address", s.local_address);
		text("machine", s.machine);
		// H5-7: an isolation host (zone-hosts.md 6.3) runs one zone, the one placement isolates there
		if (h.isMember("isolation")) {
			if (h["isolation"].isBool()) {
				s.isolation = h["isolation"].asBool();
			}
			else if (problems) {
				problems->push_back("zone_host.hosts." + host + ".isolation is not a boolean: ignored");
			}
		}
		if (s.isolation && s.max_zones != 1) {
			s.max_zones = 1;
		}
	}
	return s;
}

bool ParseControlAddress(const std::string &text, std::string &host, uint16_t &port, std::string *error)
{
	const auto colon = text.rfind(':');
	if (colon == std::string::npos || colon == 0 || colon + 1 >= text.size()) {
		SetError(error, "no host:port in [" + text + "]");
		return false;
	}
	std::string h = text.substr(0, colon);
	if (h.size() >= 2 && h.front() == '[' && h.back() == ']') {
		h = h.substr(1, h.size() - 2); // [::1]:3011
	}
	uint64_t p = 0;
	if (h.empty() || !ParseUnsigned(std::string_view(text).substr(colon + 1), 65535, p) || p == 0) {
		SetError(error, "bad host or port in [" + text + "]");
		return false;
	}
	host = h;
	port = static_cast<uint16_t>(p);
	return true;
}

void SetAdvertisedAddress(std::string address, std::string local_address)
{
	g_advertised_address       = std::move(address);
	g_advertised_local_address = std::move(local_address);
}

const std::string &AdvertisedAddress()
{
	return g_advertised_address;
}

const std::string &AdvertisedLocalAddress()
{
	return g_advertised_local_address;
}

// --- PortPool ---

PortPool::PortPool(uint16_t low, uint16_t high)
	: m_low(low)
{
	if (high > low) {
		m_used.assign(static_cast<size_t>(high - low), false);
	}
}

size_t PortPool::InUse() const
{
	return static_cast<size_t>(std::count(m_used.begin(), m_used.end(), true));
}

uint16_t PortPool::Take()
{
	for (size_t i = 0; i < m_used.size(); ++i) {
		if (!m_used[i]) {
			m_used[i] = true;
			return static_cast<uint16_t>(m_low + 1 + i);
		}
	}
	return 0;
}

bool PortPool::Give(uint16_t port)
{
	if (port <= m_low || static_cast<size_t>(port - m_low - 1) >= m_used.size()) {
		return false;
	}
	const size_t i = static_cast<size_t>(port - m_low - 1);
	if (!m_used[i]) {
		return false;
	}
	m_used[i] = false;
	return true;
}

// --- control ---

bool ParseControlLine(std::string_view line, ControlCommand &out, std::string *error)
{
	SetError(error, "");
	const auto words = Words(line);
	if (words.empty() || words[0].front() == '#') {
		return false;
	}
	ControlCommand c;
	const auto     verb = words[0];
	if (verb == "mem") {
		if (words.size() > 2 || (words.size() == 2 && words[1] != "trim")) {
			SetError(error, "usage: mem [trim]");
			return false;
		}
		c.verb = ControlVerb::Mem;
		c.trim = words.size() == 2;
		out    = c;
		return true;
	}
	if (verb == "list" || verb == "shutdown") {
		if (words.size() != 1) {
			SetError(error, std::string(verb) + " takes no argument");
			return false;
		}
		c.verb = verb == "list" ? ControlVerb::List : ControlVerb::Shutdown;
		out    = c;
		return true;
	}
	if (verb != "start" && verb != "stop") {
		SetError(error, "unknown command [" + std::string(verb) + "] (start, stop, list, shutdown, mem)");
		return false;
	}
	c.verb = verb == "start" ? ControlVerb::Start : ControlVerb::Stop;
	const size_t max_words = c.verb == ControlVerb::Start ? 2 : 3;
	if (words.size() < 2 || words.size() > max_words) {
		SetError(error, c.verb == ControlVerb::Start ? "usage: start ZONE[@INSTANCE]"
		                                             : "usage: stop ZONE[@INSTANCE] [shutdown|idle|abandon]");
		return false;
	}
	if (!ParseZoneSpec(words[1], c.zone, error)) {
		return false;
	}
	if (words.size() == 3) {
		if (!zone_thread::ParseStopKind(std::string(words[2]), c.stop) || c.stop == zone_thread::StopKind::None) {
			SetError(error, "unknown stop kind [" + std::string(words[2]) + "] (shutdown, idle, abandon, moved_out)");
			return false;
		}
	}
	out = c;
	return true;
}

ControlChannel::~ControlChannel()
{
	Close();
}

bool ControlChannel::Open(const std::string &path, std::string *error)
{
	Close();
#ifndef _WIN32
	struct stat st {};
	if (stat(path.c_str(), &st) == 0) {
		if (!S_ISFIFO(st.st_mode)) {
			SetError(error, path + " exists and is not a FIFO");
			return false;
		}
	}
	else if (mkfifo(path.c_str(), 0600) != 0) {
		SetError(error, "cannot make the FIFO " + path + ": " + std::strerror(errno));
		return false;
	}
	else {
		m_made = true;
	}
	m_read_fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (m_read_fd < 0) {
		SetError(error, "cannot open " + path + ": " + std::strerror(errno));
		Close();
		return false;
	}
	// our own writer: without one, the FIFO reads end-of-file each time the last outside writer closes it
	m_write_fd = open(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	m_path     = path;
	return true;
#else
	SetError(error, "the control FIFO needs a POSIX system");
	(void) path;
	return false;
#endif
}

void ControlChannel::Close()
{
#ifndef _WIN32
	if (m_read_fd >= 0) {
		close(m_read_fd);
	}
	if (m_write_fd >= 0) {
		close(m_write_fd);
	}
	if (m_made && !m_path.empty()) {
		unlink(m_path.c_str());
	}
#endif
	m_read_fd  = -1;
	m_write_fd = -1;
	m_made     = false;
	m_partial.clear();
}

std::vector<std::string> ControlChannel::ReadLines()
{
	std::vector<std::string> lines;
#ifndef _WIN32
	if (m_read_fd < 0) {
		return lines;
	}
	char buf[1024];
	for (;;) {
		const ssize_t n = read(m_read_fd, buf, sizeof(buf));
		if (n <= 0) {
			break; // EAGAIN (nothing more now), or end of file
		}
		m_partial.append(buf, static_cast<size_t>(n));
	}
	for (size_t nl; (nl = m_partial.find('\n')) != std::string::npos;) {
		lines.push_back(m_partial.substr(0, nl));
		m_partial.erase(0, nl + 1);
	}
	if (m_partial.size() > 4096) { // a line that never ends is not a command
		m_partial.clear();
	}
#endif
	return lines;
}

// --- Driver ---

const char *ZoneStateName(ZoneState s)
{
	switch (s) {
		case ZoneState::Starting:
			return "starting";
		case ZoneState::Running:
			return "running";
		case ZoneState::Stopping:
			return "stopping";
	}
	return "?";
}

Driver::Driver(std::string host, PortPool ports, uint32_t max_zones, Body body, hs::watchdog::Watchdog *watchdog)
	: m_host(std::move(host)), m_ports(std::move(ports)), m_max_zones(max_zones), m_body(std::move(body)),
	  m_watchdog(watchdog)
{
}

Driver::~Driver()
{
	for (auto &slot : m_zones) {
		if (slot->runner) {
			slot->runner->Reports().SetWake({});
			slot->runner->Join();
		}
		if (m_watchdog && slot->watch) {
			m_watchdog->Remove(slot->watch);
		}
	}
	m_zones.clear();
}

Driver::Slot *Driver::FindSlot(const ZoneSpec &spec)
{
	for (auto &slot : m_zones) {
		if (slot->info.spec == spec) {
			return slot.get();
		}
	}
	return nullptr;
}

zone_thread::Runner *Driver::Find(const ZoneSpec &spec)
{
	Slot *s = FindSlot(spec);
	return s ? s->runner.get() : nullptr;
}

void Driver::Wake()
{
	{
		std::lock_guard<std::mutex> lock(m_wake_mutex);
		++m_wakes;
	}
	m_wake_cv.notify_one();
}

bool Driver::Start(const ZoneSpec &spec, std::string *why)
{
	if (m_refuse_starts) {
		SetError(why, "the host is shutting down");
		return false;
	}
	if (FindSlot(spec)) {
		SetError(why, spec.Text() + " already runs on this host");
		return false;
	}
	if (m_zones.size() >= m_max_zones) {
		SetError(why, "full: the host runs " + std::to_string(m_zones.size()) + " zones (max_zones " +
		              std::to_string(m_max_zones) + ")");
		return false;
	}
	const uint16_t port = m_ports.Take();
	if (port == 0) {
		SetError(why, "full: no free port in the host's block (" + std::to_string(m_ports.ZonePorts()) +
		              " zone ports)");
		return false;
	}

	auto slot        = std::make_unique<Slot>();
	slot->info.spec  = spec;
	slot->info.port  = port;
	slot->info.state = ZoneState::Starting;
	slot->watch      = m_watchdog ? m_watchdog->Add() : nullptr;
	slot->runner     = std::make_unique<zone_thread::Runner>(spec.name);
	slot->runner->Reports().SetWake([this] { Wake(); });

	auto                       *watch = slot->watch;
	const Body                  body  = m_body;
	std::string                 error;
	if (!slot->runner->Start([body, spec, port, watch] { return body(spec, port, watch); }, &error)) {
		slot->runner->Reports().SetWake({});
		if (m_watchdog && watch) {
			m_watchdog->Remove(watch);
		}
		m_ports.Give(port);
		SetError(why, "could not start the zone thread: " + error);
		return false;
	}
	m_zones.push_back(std::move(slot));
	return true;
}

bool Driver::Stop(const ZoneSpec &spec, zone_thread::StopKind kind, std::string *why, uint64_t *id)
{
	Slot *s = FindSlot(spec);
	if (!s || s->ended) {
		SetError(why, "this host runs no " + spec.Text());
		return false;
	}
	const uint64_t sent = s->runner->Send(zone_thread::Command::MakeStop(kind));
	if (sent == 0) {
		SetError(why, spec.Text() + " refused the stop (its inbox is full, or the zone thread has ended)");
		return false;
	}
	if (id) {
		*id = sent;
	}
	s->info.state = ZoneState::Stopping;
	return true;
}

size_t Driver::Pump(std::chrono::milliseconds wait)
{
	{
		std::unique_lock<std::mutex> lock(m_wake_mutex);
		m_wake_cv.wait_for(lock, wait, [this] { return m_wakes != m_seen; });
		m_seen = m_wakes;
	}
	size_t handled = 0;
	for (auto &slot : m_zones) {
		Slot *s = slot.get();
		handled += s->runner->Reports().Drain([this, s](zone_thread::Report &r) {
			switch (r.kind) {
				case zone_thread::ReportKind::Started:
					if (s->info.state == ZoneState::Starting) {
						s->info.state = ZoneState::Running;
					}
					s->info.short_name = r.text;
					++m_started;
					break;
				case zone_thread::ReportKind::BootFailed:
					s->ended = true;
					++m_failed;
					m_last_exit = r.code;
					break;
				case zone_thread::ReportKind::Stopped:
					s->ended = true;
					if (r.code != 0) {
						++m_failed;
					}
					m_last_exit = r.code;
					break;
				case zone_thread::ReportKind::Done:
					// a stop the zone refused (a hold takes only moved_out or abandon): it runs on
					if (r.code != zone_thread::kExecRan && s->info.state == ZoneState::Stopping) {
						s->info.state = s->info.short_name.empty() ? ZoneState::Starting : ZoneState::Running;
					}
					break;
				default:
					break;
			}
			if (m_on_report) {
				m_on_report(ZoneReport{s->info.spec, s->info.port, r});
			}
		});
	}
	Reap();
	return handled;
}

void Driver::Reap()
{
	for (auto it = m_zones.begin(); it != m_zones.end();) {
		Slot *s = it->get();
		if (!s->ended) {
			++it;
			continue;
		}
		s->runner->Reports().SetWake({});
		s->runner->Join(); // the stopped report is its body's last act: the thread is ending
		// a report posted between the last drain and the join (none is expected after stopped) still reaches the hook
		s->runner->Reports().Drain([this, s](zone_thread::Report &r) {
			if (m_on_report) {
				m_on_report(ZoneReport{s->info.spec, s->info.port, r});
			}
		});
		if (m_watchdog && s->watch) {
			m_watchdog->Remove(s->watch); // the zone thread is gone
		}
		m_ports.Give(s->info.port);
		++m_ended;
		it = m_zones.erase(it);
	}
}

std::vector<ZoneInfo> Driver::Zones() const
{
	std::vector<ZoneInfo> out;
	out.reserve(m_zones.size());
	for (const auto &s : m_zones) {
		out.push_back(s->info);
	}
	return out;
}

std::string Driver::StatusText() const
{
	std::string out = "host " + m_host + " zones " + std::to_string(m_zones.size()) + "/" +
	                  std::to_string(m_max_zones) + " resume_port " + std::to_string(m_ports.ResumePort()) +
	                  " started " + std::to_string(m_started) + " ended " + std::to_string(m_ended) +
	                  (m_refuse_starts ? " shutting_down" : "") + "\n";
	for (const auto &s : m_zones) {
		out += s->info.spec.name + " " + std::to_string(s->info.spec.instance) + " " + std::to_string(s->info.port) +
		       " " + ZoneStateName(s->info.state) + " " +
		       (s->info.short_name.empty() ? std::string("-") : s->info.short_name) + "\n";
	}
	return out;
}

HeapStats ReadHeapStats()
{
	HeapStats s;
#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS memory{};
	if (GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
		s.rss_kb = memory.WorkingSetSize / 1024;
	}
#else
	if (FILE *f = std::fopen("/proc/self/status", "r")) {
		char line[256];
		while (std::fgets(line, sizeof(line), f)) {
			unsigned long long kb = 0;
			if (std::sscanf(line, "VmRSS: %llu kB", &kb) == 1) {
				s.rss_kb = kb;
				break;
			}
		}
		std::fclose(f);
	}
#endif
#if defined(HS_HEAP_SANITIZED)
	s.allocator = "sanitizer"; // in_use, free and mapped stay 0: the sanitizer's allocator is not glibc's
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
	const struct mallinfo2 mi = mallinfo2();
	s.allocator = "glibc";
	s.in_use    = mi.uordblks + mi.hblkhd;
	s.free      = mi.fordblks;
	s.mapped    = mi.hblkhd;
#else
	s.allocator = "unknown";
#endif
	return s;
}

void PrintHeapProfile()
{
#if defined(HS_HEAP_ASAN)
	// an ASan build: the live heap by allocation stack, to stderr (the top 90 %, 40 stacks)
	__sanitizer_print_memory_profile(90, 40);
#endif
}

bool TrimHeap()
{
#if defined(__GLIBC__)
	return malloc_trim(0) != 0;
#else
	return false;
#endif
}

std::string HeapStatsLine(const HeapStats &s)
{
	std::ostringstream o;
	o << "allocator=" << s.allocator << " rss_kb=" << s.rss_kb << " in_use=" << s.in_use << " free=" << s.free
	  << " mapped=" << s.mapped;
	return o.str();
}

} // namespace hs::zonehost
