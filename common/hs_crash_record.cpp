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
#include "common/hs_crash_record.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <process.h>
#endif

namespace hs::crash {

namespace {

// the calling thread's kind and zone key: constant-initialized, so the handler reads them without a TLS init call
thread_local constinit ThreadKind t_kind                   = ThreadKind::Job;
thread_local constinit char       t_zone[kZoneNameMax + 1] = {};
thread_local constinit uint32_t   t_instance               = 0;

// the process's record file (fixed buffers: the handler reads them)
constexpr size_t  kPathMax = 1024;
char              g_path[kPathMax] = {};
char              g_host[64]       = {};
std::atomic<bool> g_open{false};
std::atomic<bool> g_written{false};

// the watchdog's override
char              g_wd_zone[kZoneNameMax + 1] = {};
char              g_wd_reason[48]             = {};
uint32_t          g_wd_instance               = 0;
std::atomic<bool> g_wd_set{false};

void CopyFixed(char* dst, size_t cap, std::string_view s)
{
	const size_t n = s.size() < cap - 1 ? s.size() : cap - 1;
	std::memcpy(dst, s.data(), n);
	dst[n] = '\0';
}

// An append-only writer over a fixed buffer that never overflows: Put* stop at the end and set `full`.
struct Out {
	char*  buf;
	size_t cap;
	size_t len  = 0;
	bool   full = false;

	void Char(char c)
	{
		if (len + 1 >= cap) { // always keep room for the final newline
			full = true;
			return;
		}
		buf[len++] = c;
	}
	void Raw(const char* s)
	{
		for (; *s; ++s) {
			Char(*s);
		}
	}
	void Str(const char* s)
	{
		static const char hex[] = "0123456789abcdef";
		Char('"');
		for (; s && *s; ++s) {
			const auto c = static_cast<unsigned char>(*s);
			if (c == '"' || c == '\\') {
				Char('\\');
				Char(static_cast<char>(c));
			}
			else if (c < 0x20) {
				Raw("\\u00");
				Char(hex[c >> 4]);
				Char(hex[c & 15]);
			}
			else {
				Char(static_cast<char>(c));
			}
		}
		Char('"');
	}
	void Unsigned(uint64_t v)
	{
		char   tmp[24];
		size_t n = 0;
		do {
			tmp[n++] = static_cast<char>('0' + v % 10);
			v /= 10;
		} while (v && n < sizeof(tmp));
		while (n) {
			Char(tmp[--n]);
		}
	}
	void Signed(int64_t v)
	{
		if (v < 0) {
			Char('-');
			Unsigned(static_cast<uint64_t>(-(v + 1)) + 1);
			return;
		}
		Unsigned(static_cast<uint64_t>(v));
	}
};

uint32_t Pid()
{
#ifndef _WIN32
	return static_cast<uint32_t>(::getpid());
#else
	return static_cast<uint32_t>(_getpid());
#endif
}

} // namespace

const char* ThreadKindName(ThreadKind kind)
{
	switch (kind) {
		case ThreadKind::Host:
			return "host";
		case ThreadKind::Zone:
			return "zone";
		case ThreadKind::Network:
			return "network";
		case ThreadKind::Db:
			return "db";
		case ThreadKind::Job:
		default:
			return "job";
	}
}

void SetThreadKind(ThreadKind kind) { t_kind = kind; }
ThreadKind CurrentThreadKind() { return t_kind; }

void SetZoneKey(std::string_view short_name, uint32_t instance_id)
{
	CopyFixed(t_zone, sizeof(t_zone), short_name);
	t_instance = instance_id;
}

void ClearZoneKey()
{
	t_zone[0]  = '\0';
	t_instance = 0;
}

std::string ZoneKeyName() { return t_zone; }
uint32_t    ZoneKeyInstance() { return t_instance; }

size_t Format(char* buf, size_t cap, const Fields& f)
{
	if (!buf || cap < 2) {
		return 0;
	}
	Out o{buf, cap};
	o.Raw("{\"host\":");
	o.Str(f.host);
	o.Raw(",\"pid\":");
	o.Unsigned(f.pid);
	o.Raw(",\"signal\":");
	o.Signed(f.signal);
	o.Raw(",\"thread_kind\":");
	o.Str(f.thread_kind);
	o.Raw(",\"zone\":");
	if (f.zone && *f.zone) {
		o.Str(f.zone);
	}
	else {
		o.Raw("null");
	}
	o.Raw(",\"instance\":");
	o.Unsigned(f.instance);
	o.Raw(",\"reason\":");
	o.Str(f.reason);
	o.Raw(",\"time\":");
	o.Signed(f.time);
	o.Char('}');
	if (o.full) {
		return 0; // a cut line would not parse: nothing rather than garbage
	}
	o.buf[o.len++] = '\n'; // Char kept room for it
	return o.len;
}

std::string HostName()
{
	const char* env = std::getenv("HS_NODE_NAME");
	if (env && *env) {
		return env;
	}
	return "zone";
}

bool Open(const std::string& dir, const std::string& host, std::string* error)
{
	std::error_code ec;
	std::filesystem::create_directories(dir, ec);
	if (ec) {
		if (error) {
			*error = "cannot make " + dir + ": " + ec.message();
		}
		return false;
	}
	const std::string path = dir + "/" + host + "-" + std::to_string(Pid()) + ".rec";
	if (path.size() >= kPathMax) {
		if (error) {
			*error = "the path is too long: " + path;
		}
		return false;
	}
	g_open.store(false);
	CopyFixed(g_path, sizeof(g_path), path);
	CopyFixed(g_host, sizeof(g_host), host);
	g_written.store(false);
	g_open.store(true);
	return true;
}

bool IsOpen() { return g_open.load(); }

std::string RecordPath() { return g_open.load() ? std::string(g_path) : std::string(); }

void CloseForTest()
{
	g_open.store(false);
	g_path[0] = '\0';
	g_written.store(false);
}

void SetWatchdogOverride(std::string_view zone, uint32_t instance, std::string_view reason)
{
	g_wd_set.store(false);
	CopyFixed(g_wd_zone, sizeof(g_wd_zone), zone);
	CopyFixed(g_wd_reason, sizeof(g_wd_reason), reason);
	g_wd_instance = instance;
	g_wd_set.store(true);
}

void ClearWatchdogOverride() { g_wd_set.store(false); }

std::string CrashZoneName() { return g_wd_set.load() ? std::string(g_wd_zone) : std::string(t_zone); }

size_t FormatForThisThread(char* buf, size_t cap, int signal, int64_t time)
{
	Fields f;
	f.host   = g_host[0] ? g_host : "zone";
	f.pid    = Pid();
	f.signal = signal;
	f.time   = time;
	if (g_wd_set.load()) {
		f.thread_kind = ThreadKindName(ThreadKind::Zone);
		f.zone        = g_wd_zone;
		f.instance    = g_wd_instance;
		f.reason      = g_wd_reason;
	}
	else {
		f.thread_kind = ThreadKindName(t_kind);
		f.zone        = t_zone;
		f.instance    = t_instance;
		f.reason      = "signal";
	}
	return Format(buf, cap, f);
}

bool WriteFromHandler(int signal)
{
#ifndef _WIN32
	if (!g_open.load() || g_written.exchange(true)) {
		return false;
	}
	char         line[512];
	const size_t n = FormatForThisThread(line, sizeof(line), signal, static_cast<int64_t>(::time(nullptr)));
	if (n == 0) {
		return false;
	}
	const int fd = ::open(g_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (fd < 0) {
		return false;
	}
	size_t done = 0;
	while (done < n) {
		const ssize_t w = ::write(fd, line + done, n - done);
		if (w <= 0) {
			break;
		}
		done += static_cast<size_t>(w);
	}
	::close(fd);
	return done == n;
#else
	(void) signal;
	return false;
#endif
}

} // namespace hs::crash
