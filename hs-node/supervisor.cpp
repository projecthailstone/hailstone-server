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
#include "hs-node/supervisor.h"

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/hs_node_protocol.h"
#include "common/hs_installation.h"
#include "common/hs_release.h"
#include "common/hs_tick_page.h"
#include "common/hs_stack_key.h"

#include "fmt/format.h"
#include "uv.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include "hs-node/windows_child.h"
#include <csignal>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef __linux__
#include <sys/utsname.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

#endif
namespace hs::node {

using nlohmann::json;
namespace fs    = std::filesystem;
namespace proto = protocol;

Supervisor* Supervisor::s_instance = nullptr;

namespace {

#ifdef _WIN32
// libuv defines the Unix signal numbers it supports. The supervisor uses these only as protocol values.
#ifndef SIGKILL
constexpr int SIGKILL = 9;
#endif
#endif
constexpr uint64_t kKillAfterAbortMs = 5000;   // zone-state.md 9.1: SIGKILL 5 s after the SIGABRT
constexpr uint64_t kReadyCheckMs     = 1000;
constexpr uintmax_t kRotateBytes     = 64ull * 1024 * 1024;
constexpr int      kChildWatchdogFd  = 3;
constexpr int      kChildStatusFd    = 4;

uint64_t NowMs()
{
	return tickpage::MonotonicMs();
}

int64_t UnixNow()
{
	return static_cast<int64_t>(std::time(nullptr));
}

#ifdef __linux__
static std::string OsReleaseField(const char* key)
{
	std::ifstream file("/etc/os-release");
	std::string line;
	const std::string prefix = std::string(key) + "=";
	while (std::getline(file, line)) {
		if (line.compare(0, prefix.size(), prefix) != 0) continue;
		auto value = line.substr(prefix.size());
		if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
		                          (value.front() == '\'' && value.back() == '\'')))
			value = value.substr(1, value.size() - 2);
		return value;
	}
	return {};
}

static long VisibleProcessCount()
{
	std::error_code ec;
	long count = 0;
	for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (!name.empty() && std::all_of(name.begin(), name.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
			if (++count > (1 << 20)) return -1;
		}
	}
	return ec ? -1 : count;
}
#endif

static void AddSystem(json& report)
{
#ifdef __linux__
	struct utsname os{};
	const bool have_os = ::uname(&os) == 0;
	timespec boot{};
	const int64_t uptime = ::clock_gettime(CLOCK_BOOTTIME, &boot) == 0 ? boot.tv_sec : -1;
	report["system"] = LinuxSystem(have_os ? os.release : "", have_os ? os.machine : "",
	                               uptime, ::sysconf(_SC_NPROCESSORS_ONLN), OsReleaseField("ID"),
	                               OsReleaseField("VERSION_ID"), VisibleProcessCount());
#else
	(void) report;
#endif
}

std::string Stamp()
{
	const auto t = std::time(nullptr);
	std::tm    tm{};
#ifdef _WIN32
	gmtime_s(&tm, &t);
#else
	gmtime_r(&t, &tm);
#endif
	char buf[32];
	std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
	return buf;
}

std::string SignalName(int sig)
{
#ifdef _WIN32
	return sig == SIGKILL ? "KILL" : sig == SIGINT ? "INT" : "TERM";
#else
	const char* abbrev = sigabbrev_np(sig);
	return abbrev ? fmt::format("SIG{}", abbrev) : fmt::format("signal {}", sig);
#endif
}

std::optional<int> ParseSignal(const std::string& name)
{
	if (name.empty() || name == "TERM" || name == "SIGTERM") {
		return SIGTERM;
	}
	if (name == "INT" || name == "SIGINT") {
		return SIGINT;
	}
	if (name == "KILL" || name == "SIGKILL") {
		return SIGKILL;
	}
#ifndef _WIN32
	if (name == "HUP" || name == "SIGHUP") {
		return SIGHUP;
	}
	if (name == "QUIT" || name == "SIGQUIT") {
		return SIGQUIT;
	}
#endif
	if (name == "NONE") {
		return 0; // H5-6: no signal now (a zone host is ended by its host.shutdown); SIGKILL at the timeout
	}
	return std::nullopt;
}

std::string ReadText(const fs::path& path)
{
	std::ifstream     f(path, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

bool WriteAtomic(const fs::path& path, const std::string& text)
{
	const auto tmp = path.string() + ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) {
			return false;
		}
		f << text;
		if (!f) {
			return false;
		}
	}
	std::error_code ec;
	fs::rename(tmp, path, ec);
	return !ec;
}

// Whether host:port accepts a TCP connection within `timeout_ms` (a ready_tcp check).
bool TcpAccepts(const std::string& spec, int timeout_ms)
{
	std::string host;
	int         port = 0;
	if (!ParseHostPort(spec, host, port)) {
		return false;
	}
	addrinfo hints{};
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* res     = nullptr;
	if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
		return false;
	}
	bool ok = false;
	for (auto* ai = res; ai && !ok; ai = ai->ai_next) {
#ifdef _WIN32
		const auto fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd == INVALID_SOCKET) continue;
		u_long nonblocking = 1;
		if (ioctlsocket(fd, FIONBIO, &nonblocking) == 0) {
			if (::connect(fd, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
				ok = true;
			}
			else if (WSAGetLastError() == WSAEWOULDBLOCK) {
				WSAPOLLFD pollfd{fd, POLLOUT, 0};
				int err = 0, len = sizeof(err);
				ok = WSAPoll(&pollfd, 1, timeout_ms) == 1 && (pollfd.revents & POLLOUT) &&
					getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && !err;
			}
		}
		closesocket(fd);
#else
		const int fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
		if (fd < 0) {
			continue;
		}
		if (::connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
			ok = true;
		}
		else if (errno == EINPROGRESS) {
			pollfd pfd{fd, POLLOUT, 0};
			if (::poll(&pfd, 1, timeout_ms) == 1) {
				int       err = 0;
				socklen_t len = sizeof(err);
				ok = ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
			}
		}
		::close(fd);
#endif
	}
	freeaddrinfo(res);
	return ok;
}

template <typename Handle>
void CloseHandle(Handle*& h)
{
	if (!h) {
		return;
	}
	uv_close(reinterpret_cast<uv_handle_t*>(h), [](uv_handle_t* x) { delete reinterpret_cast<Handle*>(x); });
	h = nullptr;
}

} // namespace

std::string NodeJsonPath(const std::string& state_dir)
{
	return (fs::path(state_dir) / "node.json").string();
}

struct Supervisor::Proc {
#ifdef _WIN32
	std::unique_ptr<win::Child> child;
#endif
	ProcessSpec       spec;
	bool              dynamic = false; // added by proc.start, not from hailstorm.json
	RestartPolicy     policy;
	Watchdog          wd;
	std::string       state = "stopped"; // stopped, waiting, running, stopping, backoff, failed
	std::string       detail;
	std::string       stack_path;
	std::string       crash_id;
	int               pid           = 0;
	uint64_t          started_ms    = 0;
	int64_t           started_unix  = 0;
	uint64_t          next_start_ms = 0;
	uint64_t          stop_deadline = 0;
	uint64_t          restart_at_ms = 0; // a proc.restart with delay_ms: Tick restarts it then
	bool              stop_requested = false;
	bool              stop_signalled = false; // the stop sent its signal (false after a proc.stop "NONE")
	bool              auto_restart  = false;  // the next start is the restart policy's (proc.started's restart)
	bool              killed        = false;
	bool              ready         = false;
	bool              host_ready    = false;
	uint64_t          ready_check_ms = 0;
	int               wd_fd         = -1;
	uv_poll_t*        poll          = nullptr;
	int               restarts      = 0;
	json              last_exit;
	std::vector<Done> stop_waiters;
	uint64_t          cpu_ticks     = 0;
	uint64_t          cpu_at_ms     = 0;
	json              metrics;
	Supervisor*       owner         = nullptr;
};

struct Supervisor::Installation {
	json members;
	Done done;
	int phase = 0;
	int pending = 0;
	bool failed = false;
	bool issuing = false;
	uint64_t deadline = 0;
	std::vector<std::string> stopped;
};

Supervisor::Supervisor(Options options) : m_options(std::move(options))
{
	const auto& c = m_options.config;
	if (c.port_high >= c.port_low && c.port_low > 0) {
		m_pool = PortPool(c.port_low, c.port_high, c.block, c.spare_blocks);
	}
	s_instance = this;
}

Supervisor::~Supervisor()
{
	for (auto& p : m_procs) {
		UnwatchFd(*p, false);
	}
	CloseHandle(m_tick_timer);
	CloseHandle(m_metrics_timer);
	CloseHandle(m_prune_timer);
	if (m_sigchld) {
		uv_signal_stop(m_sigchld);
		CloseHandle(m_sigchld);
	}
	if (s_instance == this) {
		s_instance = nullptr;
	}
}

Supervisor::Proc* Supervisor::Find(const std::string& name)
{
	for (auto& p : m_procs) {
		if (p->spec.name == name) {
			return p.get();
		}
	}
	return nullptr;
}

const Supervisor::Proc* Supervisor::Find(const std::string& name) const
{
	for (const auto& p : m_procs) {
		if (p->spec.name == name) {
			return p.get();
		}
	}
	return nullptr;
}

Supervisor::Proc& Supervisor::Add(const ProcessSpec& spec)
{
	auto p    = std::make_unique<Proc>();
	p->spec   = spec;
	p->owner  = this;
	p->policy = RestartPolicy(m_options.config.crash_limit, uint64_t(m_options.config.crash_window_s) * 1000);
	p->wd     = Watchdog(uint64_t(m_options.config.hang_kill_ms), kKillAfterAbortMs);
	m_procs.push_back(std::move(p));
	return *m_procs.back();
}

std::string Supervisor::BinPath(const ProcessSpec& spec) const
{
	if (!spec.release.empty()) {
		return (fs::path(m_options.server_dir) / "releases" / spec.release / "bin" / spec.bin).string();
	}
	fs::path b(spec.bin);
	return b.is_absolute() ? b.string() : (fs::path(m_options.server_dir) / b).lexically_normal().string();
}

bool Supervisor::Start(bool resume, std::string& error)
{
	auto* loop = EQ::EventLoop::Get().Handle();
	std::error_code ec;
	fs::create_directories(fs::path(m_options.state_dir) / "tick", ec);
	fs::create_directories(fs::path(m_options.log_dir) / "node", ec);
	fs::create_directories(fs::path(m_options.log_dir) / "crash", ec);

#ifndef _WIN32
	m_sigchld = new uv_signal_t;
	uv_signal_init(loop, m_sigchld);
	m_sigchld->data = this;
	uv_signal_start(m_sigchld, [](uv_signal_t* h, int) { static_cast<Supervisor*>(h->data)->Reap(); }, SIGCHLD);

#endif
	if (resume) {
		if (!LoadTable(error)) {
			return false;
		}
	}
	for (const auto& spec : m_options.config.processes) {
		if (auto* p = Find(spec.name)) {
			if (!p->dynamic) {
				p->spec = spec; // the configured entry as hailstorm.json says now; used from its next start
			}
			continue;
		}
		auto& p = Add(spec);
		if (spec.autostart) {
			p.state         = "backoff";
			p.next_start_ms = 0;
			p.detail        = "boot";
		}
	}
	Reap(); // exits that happened while the old image exec'd the new one

	m_tick_timer       = new uv_timer_t;
	uv_timer_init(loop, m_tick_timer);
	m_tick_timer->data = this;
	uv_timer_start(m_tick_timer, [](uv_timer_t* t) { static_cast<Supervisor*>(t->data)->Tick(); }, 0, 250);

	m_metrics_timer       = new uv_timer_t;
	uv_timer_init(loop, m_metrics_timer);
	m_metrics_timer->data = this;
	uv_timer_start(m_metrics_timer, [](uv_timer_t* t) { static_cast<Supervisor*>(t->data)->Metrics(); }, 10000, 10000);

	m_prune_timer       = new uv_timer_t;
	uv_timer_init(loop, m_prune_timer);
	m_prune_timer->data = this;
	uv_timer_start(m_prune_timer, [](uv_timer_t* t) { static_cast<Supervisor*>(t->data)->PruneLogsNow(); }, 5000, 3600 * 1000);

	Persist();
	return true;
}

bool Supervisor::DepsReady(const Proc& p, std::string& waiting_for) const
{
	for (const auto& a : p.spec.after) {
		const auto* d = Find(a);
		if (!d || d->pid == 0 || !d->ready) {
			waiting_for = a;
			return false;
		}
	}
	return true;
}

bool Supervisor::CheckReady(Proc& p)
{
	if (p.ready || p.pid == 0) {
		return p.ready;
	}
	const auto now = NowMs();
	if (now - p.ready_check_ms < kReadyCheckMs) {
		return false;
	}
	p.ready_check_ms = now;
	if (TcpAccepts(p.spec.ready_tcp, 100)) {
		p.ready = true;
		LogInfo("[{}] is ready ([{}] accepts)", p.spec.name, p.spec.ready_tcp);
		Persist();
	}
	return p.ready;
}

bool Supervisor::VerifyRelease(const std::string& release, std::string& error)
{
	if (m_verified_releases[release]) {
		return true;
	}
	if (!hs::release::IsReleaseName(release)) {
		error = fmt::format("'{}' is not a release name", release);
		return false;
	}
	const auto root = fs::path(m_options.server_dir) / "releases" / release;
	if (m_options.release_key_override == "none") {
		LogWarning("Release [{}] used without checking its signature (HS_RELEASE_PUB=none)", release);
		m_verified_releases[release] = true;
		return true;
	}
	std::string key_file = m_options.release_key_override;
	if (key_file.empty()) {
		key_file = m_options.config.release_key.empty() ? std::string("release.pub") : m_options.config.release_key;
		if (!fs::path(key_file).is_absolute()) {
			key_file = (fs::path(m_options.server_dir) / key_file).string();
		}
	}
	const auto key = hs::release::ParsePublicKey(ReadText(key_file));
	if (!key) {
		error = fmt::format("no release key in {} (deploy.release_key): releases are not run unchecked", key_file);
		return false;
	}
	if (!hs::release::VerifyRelease(root, *key, &error)) {
		error = fmt::format("release {} does not verify: {}", release, error);
		return false;
	}
	LogInfo("Release [{}] verified", release);
	m_verified_releases[release] = true;
	return true;
}

bool Supervisor::TryStart(Proc& p, std::string& error)
{
	std::string waiting;
	if (!DepsReady(p, waiting)) {
		if (p.state != "waiting") {
			LogInfo("[{}] waits for [{}]", p.spec.name, waiting);
		}
		p.state  = "waiting";
		p.detail = "waiting for " + waiting;
		return true;
	}
#ifdef _WIN32
	auto bin = BinPath(p.spec);
	if (fs::path(bin).extension().empty()) bin += ".exe";
#else
	const auto bin = BinPath(p.spec);
#endif
	if (!p.spec.release.empty() && !VerifyRelease(p.spec.release, error)) {
		return false;
	}
#ifdef _WIN32
	std::error_code executable_error;
	if (!fs::is_regular_file(bin, executable_error)) {
#else
	if (::access(bin.c_str(), X_OK) != 0) {
#endif
		error = fmt::format("{} is not an executable file", bin);
		return false;
	}
	std::optional<PortPool::Lease> lease;
	if (!p.spec.ports.empty()) {
		lease = m_pool.Take(p.spec.name, p.spec.ports == "spare");
		if (!lease) {
			error = fmt::format(
				"no free port block (node.ports '{}', {} free, {} kept spare)", m_options.config.ports, m_pool.Free(),
				m_options.config.spare_blocks
			);
			return false;
		}
	}

	std::map<std::string, std::string> vars{
		{"name", p.spec.name},
		{"node", m_options.config.id},
		{"server", m_options.server_dir},
		{"state", m_options.state_dir},
		{"watchdog_fd", std::to_string(kChildWatchdogFd)},
	};
	if (lease) {
		vars["ports"]     = fmt::format("{}-{}", lease->low, lease->high);
		vars["port_low"]  = std::to_string(lease->low);
		vars["port_high"] = std::to_string(lease->high);
	}
	std::vector<std::string> argv{bin};
	for (auto& a : ExpandArgs(p.spec.args, vars)) {
		argv.push_back(std::move(a));
	}
	std::map<std::string, std::string> env_set{
		{"HS_NODE_NAME", p.spec.name},
		{"HS_NODE_ID", m_options.config.id},
		{"HS_NODE_STATE", m_options.state_dir},
	};
	if (lease) {
		env_set["HS_NODE_PORTS"] = vars["ports"];
	}
	if (p.spec.watchdog) {
		env_set["HS_NODE_WATCHDOG_FD"] = std::to_string(kChildWatchdogFd);
	}
	for (const auto& [k, v] : p.spec.env) {
		env_set[k] = v;
	}
	p.stack_path = hs::crash::NewStackPath(m_options.state_dir);
	p.crash_id = hs::crash::StackIdFromPath(p.stack_path);
	env_set["HS_NODE_STACK_PATH"] = p.stack_path;
	if (!p.crash_id.empty()) {
		env_set["HS_NODE_CRASH_ID"] = p.crash_id;
		env_set["HS_NODE_CRASH_DIR"] = (fs::path(m_options.server_dir) / "logs" / "crashes").string();
	}
#ifndef _WIN32
	std::vector<std::string> envs;
	for (char** e = environ; e && *e; ++e) {
		std::string_view kv(*e);
		const auto       eq = kv.find('=');
		const auto       k  = std::string(kv.substr(0, eq));
		if (env_set.count(k) || k.rfind("HS_NODE_", 0) == 0) {
			continue;
		}
		envs.emplace_back(kv);
	}
	for (const auto& [k, v] : env_set) {
		envs.push_back(k + "=" + v);
	}
	std::vector<char*> c_argv, c_env;
	for (auto& a : argv) {
		c_argv.push_back(a.data());
	}
	c_argv.push_back(nullptr);
	for (auto& e : envs) {
		c_env.push_back(e.data());
	}
	c_env.push_back(nullptr);
#endif
	const auto cwd = p.spec.cwd.empty() ? m_options.server_dir
	                 : fs::path(p.spec.cwd).is_absolute() ? p.spec.cwd
	                 : (fs::path(m_options.server_dir) / p.spec.cwd).string();

	// stdout and stderr: logs/node/<name>.log, rotated at 64 MiB
	const auto      log_path = fs::path(m_options.log_dir) / "node" / (p.spec.name + ".log");
	std::error_code ec;
	if (fs::exists(log_path, ec) && fs::file_size(log_path, ec) > kRotateBytes) {
		fs::rename(log_path, log_path.string() + "." + Stamp(), ec);
	}
#ifdef _WIN32
	if (!fs::is_directory(cwd, ec)) {
		error = fmt::format("cannot enter working directory {}", cwd);
		return false;
	}
	auto child = std::make_unique<win::Child>();
	if (!child->Start(argv, env_set, cwd, log_path, p.spec.watchdog, error)) {
		return false;
	}
	const auto pid = static_cast<int>(child->Pid());
	p.child = std::move(child);
#else
	const int log_fd = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (log_fd < 0) {
		error = fmt::format("cannot open {}: {}", log_path.string(), std::strerror(errno));
		return false;
	}
	const auto banner = fmt::format("=== hs-node {}: start {} ({})\n", Stamp(), p.spec.name, bin);
	(void) !::write(log_fd, banner.data(), banner.size());

	int wd[2]     = {-1, -1};
	int status[2] = {-1, -1};
	if (p.spec.watchdog && ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wd) != 0) {
		error = fmt::format("socketpair: {}", std::strerror(errno));
		::close(log_fd);
		return false;
	}
	if (::pipe2(status, O_CLOEXEC) != 0) {
		error = fmt::format("pipe: {}", std::strerror(errno));
		::close(log_fd);
		if (wd[0] >= 0) {
			::close(wd[0]);
			::close(wd[1]);
		}
		return false;
	}

	const pid_t pid = ::fork();
	if (pid == 0) {
		// the child: async-signal-safe calls only until execve
		::setpgid(0, 0);
		struct sigaction dfl{};
		dfl.sa_handler = SIG_DFL;
		for (int s = 1; s < NSIG; ++s) {
			if (s != SIGKILL && s != SIGSTOP) {
				::sigaction(s, &dfl, nullptr);
			}
		}
		sigset_t none;
		sigemptyset(&none);
		::sigprocmask(SIG_SETMASK, &none, nullptr);
		const int devnull = ::open("/dev/null", O_RDONLY);
		const int n_hi = devnull >= 0 ? ::fcntl(devnull, F_DUPFD, 64) : -1;
		const int l_hi = ::fcntl(log_fd, F_DUPFD, 64);
		const int s_hi = ::fcntl(status[1], F_DUPFD, 64);
		const int w_hi = wd[1] >= 0 ? ::fcntl(wd[1], F_DUPFD, 64) : -1;
		if (n_hi >= 0) {
			::dup2(n_hi, 0);
		}
		::dup2(l_hi, 1);
		::dup2(l_hi, 2);
		if (w_hi >= 0) {
			::dup2(w_hi, kChildWatchdogFd);
		}
		else {
			::close(kChildWatchdogFd);
		}
		::dup2(s_hi, kChildStatusFd);
		::fcntl(kChildStatusFd, F_SETFD, FD_CLOEXEC);
		if (::close_range(kChildStatusFd + 1, ~0U, 0) != 0) {
			for (int fd = kChildStatusFd + 1; fd < 4096; ++fd) {
				::close(fd);
			}
		}
		if (::chdir(cwd.c_str()) == 0) {
			::execve(c_argv[0], c_argv.data(), c_env.data());
		}
		const int e = errno;
		(void) !::write(kChildStatusFd, &e, sizeof(e));
		::_exit(127);
	}
	::close(status[1]);
	::close(log_fd);
	if (wd[1] >= 0) {
		::close(wd[1]);
	}
	if (pid < 0) {
		error = fmt::format("fork: {}", std::strerror(errno));
		::close(status[0]);
		if (wd[0] >= 0) {
			::close(wd[0]);
		}
		return false;
	}
	int     child_errno = 0;
	ssize_t n;
	do {
		n = ::read(status[0], &child_errno, sizeof(child_errno));
	} while (n < 0 && errno == EINTR);
	::close(status[0]);
	if (n == sizeof(child_errno)) {
		int st = 0;
		::waitpid(pid, &st, 0);
		if (wd[0] >= 0) {
			::close(wd[0]);
		}
		error = fmt::format("cannot run {} (in {}): {}", bin, cwd, std::strerror(child_errno));
		return false;
	}

#endif
	p.pid            = pid;
	p.started_ms     = NowMs();
	p.started_unix   = UnixNow();
	p.state          = "running";
	p.detail.clear();
	p.stop_requested = false;
	p.stop_signalled = false;
	p.killed         = false;
	p.ready          = p.spec.ready_tcp.empty();
	p.host_ready     = false;
	p.ready_check_ms = 0;
	p.cpu_ticks      = 0;
	p.cpu_at_ms      = 0;
	p.metrics        = json();
	p.wd.Reset();
#ifdef _WIN32
	if (p.spec.watchdog) p.wd_fd = 0; // sentinel for Tick, never an OS descriptor
#else
	p.wd_fd = wd[0];
	if (p.wd_fd >= 0) {
		WatchFd(p);
	}
#endif
	LogInfo(
		"[{}] started: pid [{}], [{}]{}{}", p.spec.name, pid, bin, lease ? fmt::format(", ports [{}]", vars["ports"]) : "",
		p.spec.watchdog ? ", watchdog on" : ""
	);
	Persist();
	// H5-6: every start, for hs_process_events (kind start, or restart when the restart policy started it again)
	Emit(proto::op::kStarted, json{
		{"node", m_options.config.id}, {"name", p.spec.name}, {"pid", pid}, {"release", p.spec.release},
		{"kind", p.spec.kind}, {"restart", p.auto_restart}, {"restarts", p.restarts},
		{"ports", lease ? json(vars["ports"]) : json(nullptr)}, {"at", UnixNow()},
	});
	p.auto_restart = false;
	return true;
}

#ifdef _WIN32
void Supervisor::UnwatchFd(Proc& p, bool)
{
	p.wd_fd = -1;
	p.child.reset(); // closing the job reaps any descendants
}

void Supervisor::OnWatchdogReadable(Proc& p)
{
	if (p.child && p.child->Pulse()) {
		const bool first = !p.wd.Armed();
		p.wd.OnByte(NowMs());
		if (first) Persist();
	}
}

void Supervisor::Reap()
{
	// Stop callbacks can add processes. Collect exits before invoking any of them.
	std::vector<std::pair<Proc*, int>> exits;
	for (auto& p : m_procs) {
		int status = 0;
		if (p->child && p->child->Exited(status)) exits.emplace_back(p.get(), status);
	}
	for (const auto& [proc, status] : exits) HandleExit(*proc, status);
}

#else
void Supervisor::WatchFd(Proc& p)
{
	if (p.wd_fd < 0 || p.poll) {
		return;
	}
	::fcntl(p.wd_fd, F_SETFL, ::fcntl(p.wd_fd, F_GETFL) | O_NONBLOCK);
	p.poll = new uv_poll_t;
	if (uv_poll_init(EQ::EventLoop::Get().Handle(), p.poll, p.wd_fd) != 0) {
		delete p.poll;
		p.poll = nullptr;
		LogWarning("[{}] watchdog fd [{}] cannot be watched", p.spec.name, p.wd_fd);
		return;
	}
	p.poll->data = &p;
	uv_poll_start(p.poll, UV_READABLE, [](uv_poll_t* h, int, int) {
		auto* proc = static_cast<Proc*>(h->data);
		proc->owner->OnWatchdogReadable(*proc);
	});
}

void Supervisor::UnwatchFd(Proc& p, bool close_fd)
{
	if (p.poll) {
		uv_poll_stop(p.poll);
		CloseHandle(p.poll);
	}
	if (close_fd && p.wd_fd >= 0) {
		::close(p.wd_fd);
		p.wd_fd = -1;
	}
}

void Supervisor::OnWatchdogReadable(Proc& p)
{
	char buf[256];
	for (;;) {
		const auto n = ::recv(p.wd_fd, buf, sizeof(buf), MSG_DONTWAIT);
		if (n > 0) {
			const bool first = !p.wd.Armed();
			p.wd.OnByte(NowMs());
			if (first) {
				LogInfo("[{}] watchdog armed (first byte)", p.spec.name);
				Persist(); // node.json (hs-node status, a re-exec) shows it armed
			}
			continue;
		}
		if (n == 0) { // the child closed its end (it exited, or exec'd something that closed it)
			UnwatchFd(p, true);
		}
		return;
	}
}

void Supervisor::Reap()
{
	for (;;) {
		int         st  = 0;
		const pid_t pid = ::waitpid(-1, &st, WNOHANG);
		if (pid <= 0) {
			return;
		}
		bool known = false;
		for (auto& p : m_procs) {
			if (p->pid == pid) {
				HandleExit(*p, st);
				known = true;
				break;
			}
		}
		if (!known) {
			LogDebug("Reaped pid [{}], not in the table", pid);
		}
	}
}

#endif
void Supervisor::HandleExit(Proc& p, int st)
{
	const auto now = NowMs();
	const int  pid = p.pid;
	ExitInfo   e;
#ifdef _WIN32
	e.exited = true;
	e.status = st;
	e.signal = p.killed ? SIGKILL : 0;
	e.core   = false;
#else
	e.exited = WIFEXITED(st);
	e.status = e.exited ? WEXITSTATUS(st) : 0;
	e.signal = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
	e.core   = WIFSIGNALED(st) && WCOREDUMP(st);
#endif
	e.stop   = p.stop_requested || m_shutting_down;
	e.hang   = p.wd.Fired() && !e.stop;

#ifndef _WIN32
	// What the entry left in its process group (D5-4b: Spire's `http:serve` forks a child that holds its port; a
	// kill -9 of the parent, or a parent that ends without forwarding SIGTERM, leaves that child serving): SIGKILL it
	// now, so the restart can bind. The group's id is the dead leader's pid, which the kernel does not hand out again
	// while the group has members, so this never reaches an unrelated process.
	if (pid > 1 && ::kill(-pid, 0) == 0) {
		LogWarning("[{}] pid [{}] ended and left processes in its group: SIGKILL to them", p.spec.name, pid);
		::kill(-pid, SIGKILL);
	}

#endif
	// drain the watchdog's last bytes, then drop it
	UnwatchFd(p, true);

	// the crash record (H5-4c's writer), and after a SIGKILL the tick page
	const auto record = FindCrashRecord(fs::path(m_options.log_dir) / "crash", static_cast<uint32_t>(pid), p.started_unix - 1);
	json       tick   = nullptr;
	std::optional<tickpage::Slot> stuck;
	{
		std::error_code ec;
		const auto      dir    = fs::path(m_options.state_dir) / "tick";
		const auto      suffix = fmt::format("-{}.page", pid);
		for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
			const auto name = it->path().filename().string();
			if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
				continue;
			}
			std::string error;
			const auto  page = tickpage::ReadFile(it->path().string(), &error);
			if (page && e.signal == SIGKILL) {
				stuck = tickpage::FindStuck(*page, now, uint64_t(m_options.config.stuck_abort_s) * 1000);
				json slots = json::array();
				for (const auto& s : page->slots) {
					slots.push_back(json{
						{"zone", s.short_name}, {"zone_id", s.zone_id}, {"instance", s.instance_id},
						{"phase", tickpage::PhaseName(s.phase)}, {"in_tick", s.InTick()},
						{"tick_age_ms", s.InTick() && now >= s.tick_start ? now - s.tick_start : 0},
					});
				}
				tick = json{{"host", page->host}, {"slots", slots}, {"stuck", nullptr}};
				if (stuck) {
					tick["stuck"] = json{
						{"zone", stuck->short_name}, {"zone_id", stuck->zone_id}, {"instance", stuck->instance_id},
						{"phase", tickpage::PhaseName(stuck->phase)}, {"tick_age_ms", now - stuck->tick_start},
					};
				}
			}
			else if (!page) {
				LogWarning("[{}] tick page [{}] unreadable: {}", p.spec.name, it->path().string(), error);
			}
			fs::remove(it->path(), ec); // a dead process's page
			break;
		}
	}
	e.by_zone = p.spec.kind == "zonehost" && p.host_ready &&
	            !e.stop && (record ? AttributedToZone(*record) :
	                        stuck && stuck->phase != static_cast<uint32_t>(tickpage::TickPhase::Db));

	// a core file the kernel wrote into the working folder (core_pattern "core" or "core.%p")
	json core = nullptr;
	if (e.core) {
		const auto      cwd = p.spec.cwd.empty() ? fs::path(m_options.server_dir)
		                      : fs::path(p.spec.cwd).is_absolute() ? fs::path(p.spec.cwd)
		                      : fs::path(m_options.server_dir) / p.spec.cwd;
		std::error_code ec;
		for (const auto& name : {fmt::format("core.{}", pid), std::string("core")}) {
			const auto from = cwd / name;
			if (!fs::is_regular_file(from, ec)) {
				continue;
			}
			const auto dir = fs::path(m_options.server_dir) / "cores" / (p.spec.release.empty() ? "local" : p.spec.release);
			fs::create_directories(dir, ec);
			const auto to = dir / fmt::format("{}.{}", p.spec.name, pid);
			fs::rename(from, to, ec);
			if (!ec) {
				core = to.string();
			}
			break;
		}
	}

	const auto cls      = Classify(e);
	const auto ran_ms   = p.started_ms && now > p.started_ms ? now - p.started_ms : 0;
	const auto decision = p.policy.OnExit(cls, e.by_zone, p.spec.restart, now, ran_ms);

	p.pid = 0;
	p.ready = false;
	p.auto_restart = decision.restart && !m_shutting_down;
	if (decision.restart && !m_shutting_down) {
		p.state         = "backoff";
		p.next_start_ms = now + decision.delay_ms;
		p.detail        = fmt::format("restart in {} ms", decision.delay_ms);
		++p.restarts;
	}
	else if (decision.crash_loop) {
		p.state  = "failed";
		p.detail = fmt::format(
			"crash loop: {} abnormal exits within {} s; not restarted until started by hand", decision.in_window,
			m_options.config.crash_window_s
		);
	}
	else {
		p.state  = "stopped";
		p.detail = e.stop ? "stopped" : std::string(ReasonName(e));
	}
	if (p.state != "backoff") {
		m_pool.Give(p.spec.name);
	}

	json out{
		{"node", m_options.config.id},
		{"name", p.spec.name},
		{"pid", pid},
		{"status", e.exited ? json(e.status) : json(nullptr)},
		{"signal", e.signal},
		{"signal_name", e.signal ? json(SignalName(e.signal)) : json(nullptr)},
		{"reason", ReasonName(e)},
		{"counted", decision.counted},
		{"by_zone", e.by_zone},
		{"in_window", decision.in_window},
		{"crash_loop", decision.crash_loop},
		{"restart_in_ms", decision.restart && !m_shutting_down ? json(decision.delay_ms) : json(nullptr)},
		{"state", p.state},
		{"ran_ms", ran_ms},
		{"release", p.spec.release},
		{"breadcrumb", record ? json(record->line) : json(nullptr)},
		{"tick_page", tick},
		{"core", core},
		{"at", UnixNow()},
	};
	if (!p.crash_id.empty()) out["crash_id"] = p.crash_id;
	const auto stack_key = hs::crash::TakeStackKey(p.stack_path);
	p.stack_path.clear();
	if (!stack_key.empty() && cls == ExitClass::Abnormal) {
		out["stack_key"] = stack_key;
	}
	p.last_exit = out;

	const auto how = e.exited ? fmt::format("exit {}", e.status) : SignalName(e.signal);
	if (decision.crash_loop) {
		LogError(
			"[{}] pid [{}] ended ({}, {}): {} abnormal exits within {} s, crash-loop stop: not restarted (hsctl proc start {})",
			p.spec.name, pid, how, ReasonName(e), decision.in_window, m_options.config.crash_window_s, p.spec.name
		);
	}
	else if (cls == ExitClass::Abnormal) {
		LogWarning(
			"[{}] pid [{}] ended ({}, {}){}{}; {}", p.spec.name, pid, how, ReasonName(e),
			e.by_zone ? ", attributed to a zone (not counted)" : fmt::format(", {} of {} in the window", decision.in_window, m_options.config.crash_limit),
			record ? fmt::format(", crash record [{}]", record->line) : "", p.detail
		);
	}
	else {
		LogInfo("[{}] pid [{}] ended ({}, {}); {}", p.spec.name, pid, how, ReasonName(e), p.detail);
	}
	if (stuck) {
		LogWarning("[{}] tick page: zone [{}] instance [{}] was in a tick for [{}] ms ({})", p.spec.name, stuck->short_name,
			stuck->instance_id, now - stuck->tick_start, tickpage::PhaseName(stuck->phase));
	}

	Persist();
	{
		auto ev         = out;
		ev["port_pool"] = m_pool.Json(); // the block this exit gave back (slice D5-6a); hs-control keeps it off the exit list
		Emit(proto::op::kExit, ev);
	}

	auto waiters = std::move(p.stop_waiters);
	p.stop_waiters.clear();
	p.stop_requested = false;
	for (auto& w : waiters) {
		Result r;
		r.ok   = true;
		r.body = json{{"name", p.spec.name}, {"state", p.state}, {"exit", out}};
		w(std::move(r));
	}
}

void Supervisor::Tick()
{
#ifdef _WIN32
	Reap();
#endif
	const auto now = NowMs();
	// hs-node's own loop can stall (a release's files hashed for its first start, a slow disk): the children's
	// watchdog bytes then wait in their pipes, unread. Each is read below before its watchdog is judged, so a stall of
	// hs-node is never taken for a hang of the host (wave 15: both zone hosts were aborted after a 10 s stall).
	if (m_last_tick_ms && now > m_last_tick_ms + 2000) {
		LogWarning("hs-node's loop stalled for [{}] ms (tick every 250 ms)", now - m_last_tick_ms);
	}
	m_last_tick_ms = now;
	for (auto& up : m_procs) {
		auto& p = *up;
		if (p.restart_at_ms && now >= p.restart_at_ms && !m_shutting_down) {
			p.restart_at_ms = 0;
			LogInfo("[{}] restart (asked with a delay)", p.spec.name);
			RestartProcess(json{{"name", p.spec.name}}, [name = p.spec.name](Result r) {
				if (!r.ok) {
					LogError("[{}] delayed restart: {}", name, r.message);
				}
			});
			continue; // the entry may have been started again: the next tick looks at it
		}
		if (p.state == "running" && p.pid) {
			CheckReady(p);
			if (p.wd_fd >= 0) {
				OnWatchdogReadable(p); // the bytes that came while the loop did something else
			}
			switch (p.wd.Tick(now)) {
				case Watchdog::Action::Abort:
					LogError(
						"[{}] pid [{}] hung: no watchdog byte for [{}] ms; SIGABRT (SIGKILL in {} s)", p.spec.name, p.pid,
						now - p.wd.LastByte(), kKillAfterAbortMs / 1000
					);
#ifdef _WIN32
					p.child->Stop();
#else
					::kill(p.pid, SIGABRT);
					::kill(p.pid, SIGCONT); // a stopped process takes the abort, and its crash handler runs
#endif
					break;
				case Watchdog::Action::Kill:
					LogError("[{}] pid [{}] still there 5 s after SIGABRT: SIGKILL", p.spec.name, p.pid);
#ifdef _WIN32
					p.child->Kill();
#else
					::kill(-p.pid, SIGKILL);
					::kill(p.pid, SIGKILL);
#endif
					break;
				case Watchdog::Action::None:
					break;
			}
		}
		else if (p.state == "stopping" && p.pid && !p.killed && now >= p.stop_deadline) {
			LogWarning("[{}] pid [{}] did not stop in time: SIGKILL", p.spec.name, p.pid);
#ifdef _WIN32
			p.child->Kill();
#else
			::kill(-p.pid, SIGKILL);
			::kill(p.pid, SIGKILL);
#endif
			p.killed = true;
		}
		else if ((p.state == "backoff" || p.state == "waiting") && !m_shutting_down && now >= p.next_start_ms) {
			std::string error;
			if (!TryStart(p, error)) {
				const auto d = p.policy.OnExit(ExitClass::Abnormal, false, p.spec.restart, now, 0);
				if (d.crash_loop || !d.restart) {
					p.state  = "failed";
					p.detail = fmt::format("cannot start: {}", error);
					m_pool.Give(p.spec.name); // a block taken by this attempt (or held from the last run) is free again
					LogError("[{}] cannot start: {}; not retried (hsctl proc start {})", p.spec.name, error, p.spec.name);
				}
				else {
					p.state         = "backoff";
					p.next_start_ms = now + d.delay_ms;
					p.detail        = fmt::format("cannot start: {}; again in {} ms", error, d.delay_ms);
					LogError("[{}] cannot start: {}; trying again in [{}] ms", p.spec.name, error, d.delay_ms);
				}
				p.last_exit = json{
					{"node", m_options.config.id}, {"name", p.spec.name}, {"pid", 0}, {"status", nullptr}, {"signal", 0},
					{"reason", proto::reason::kExit}, {"error", error}, {"counted", d.counted}, {"crash_loop", d.crash_loop},
					{"state", p.state}, {"at", UnixNow()},
				};
				Persist();
				auto ev         = p.last_exit;
				ev["port_pool"] = m_pool.Json();
				Emit(proto::op::kExit, ev);
			}
		}
	}
	if (m_installation) AdvanceInstallation();
	if (m_shutting_down && m_shutdown_done) {
		const bool any = std::any_of(m_procs.begin(), m_procs.end(), [](const auto& p) { return p->pid != 0; });
		if (!any) {
			auto done       = std::move(m_shutdown_done);
			m_shutdown_done = nullptr;
			done();
		}
	}
}

void Supervisor::Metrics()
{
	const auto now   = NowMs();
#ifdef _WIN32
	constexpr long ticks = 10000000; // GetProcessTimes uses 100 ns units
#else
	const long ticks = ::sysconf(_SC_CLK_TCK);
#endif
	for (auto& up : m_procs) {
		auto& p = *up;
		if (!p.pid) {
			p.metrics = json();
			continue;
		}
#ifdef _WIN32
		Memory mem{};
		uint64_t cpu = 0;
		if (p.child) p.child->Metrics(cpu, mem.rss_kb, mem.private_kb);
#else
		const auto mem   = ParseSmapsRollup(ReadText(fmt::format("/proc/{}/smaps_rollup", p.pid)));
		const auto cpu   = ParseStatCpuTicks(ReadText(fmt::format("/proc/{}/stat", p.pid)));
#endif
		double     pct   = 0;
		if (p.cpu_at_ms && now > p.cpu_at_ms && cpu >= p.cpu_ticks && ticks > 0) {
			pct = double(cpu - p.cpu_ticks) / double(ticks) / (double(now - p.cpu_at_ms) / 1000.0) * 100.0;
		}
		p.cpu_ticks = cpu;
		p.cpu_at_ms = now;

		// a long-running child's log: copied and truncated in place past 64 MiB (it holds the file open)
		std::string rotate_error;
		const auto  log_path = fs::path(m_options.log_dir) / "node" / (p.spec.name + ".log");
		if (RotateLogInPlace(log_path, kRotateBytes, Stamp(), rotate_error)) {
			LogInfo("[{}] log rotated ([{}] past {} MiB)", p.spec.name, log_path.string(), kRotateBytes >> 20);
		}
		else if (!rotate_error.empty()) {
			LogWarning("[{}] log not rotated: {}", p.spec.name, rotate_error);
		}
		p.metrics   = json{{"rss_kb", mem.rss_kb}, {"pss_kb", mem.pss_kb}, {"private_kb", mem.private_kb},
		                   {"cpu_pct", std::round(pct * 10) / 10}};
	}
	// the pool too: hs-control's deploy plan counts free blocks now, not at the node's hello (slice D5-6a); and the
	// releases here now, so a release staged after the hello is seen by a rolling restart (H5-8, wave 15)
	auto table = TableJson();
	json report{{"node", m_options.config.id}, {"processes", table["processes"]},
		{"port_pool", table["port_pool"]}, {"releases", ReleasesJson()}};
	AddSystem(report);
#ifdef __linux__
	report["system"].update(m_host_metrics.Sample(NowMs(), ReadText("/proc/stat"), ReadText("/proc/meminfo"),
	                                              ReadText("/proc/diskstats"), ReadText("/proc/net/dev")));
#endif
	Emit(proto::op::kMetrics, report);
}

void Supervisor::PruneLogsNow()
{
	const auto n = PruneLogs(m_options.log_dir, m_options.config.log_days, fs::file_time_type::clock::now());
	if (n) {
		LogInfo("Logs: [{}] files older than [{}] days removed", n, m_options.config.log_days);
	}
}

json Supervisor::ProcJson(const Proc& p) const
{
	const auto lease = m_pool.Held(p.spec.name);
	const auto now   = NowMs();
	return json{
		{"name", p.spec.name},
		{"state", p.state},
		{"detail", p.detail},
		{"pid", p.pid},
		{"bin", BinPath(p.spec)},
		{"release", p.spec.release},
		{"kind", p.spec.kind},
		{"restart", RestartModeName(p.spec.restart)},
		{"dynamic", p.dynamic},
		{"ready", p.ready},
		{"host_ready", p.host_ready}, // H5-6: the zone host said hello to hs-control (proc.ready)
		{"watchdog", p.spec.watchdog ? (p.wd.Armed() ? "armed" : "waiting") : "off"},
		{"started_at", p.pid ? json(p.started_unix) : json(nullptr)},
		{"uptime_s", p.pid && now > p.started_ms ? (now - p.started_ms) / 1000 : 0},
		{"restarts", p.restarts},
		{"in_window", static_cast<int>(p.policy.Window().size())},
		{"backoff_ms", p.policy.Backoff()},
		{"ports", lease ? json(fmt::format("{}-{}", lease->low, lease->high)) : json(nullptr)},
		{"memory", p.metrics},
		{"last_exit", p.last_exit},
	};
}

json Supervisor::TableJson() const
{
	json list = json::array();
	for (const auto& p : m_procs) {
		list.push_back(ProcJson(*p));
	}
	return json{{"processes", list}, {"port_pool", m_pool.Json()}};
}

json Supervisor::ReleasesJson() const
{
	json            releases = json::array();
	std::error_code ec;
	for (fs::directory_iterator it(fs::path(m_options.server_dir) / "releases", ec), end; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (it->is_directory(ec) && hs::release::IsReleaseName(name)) {
			releases.push_back(name);
		}
	}
	return releases;
}

json Supervisor::HelloJson() const
{
	const json releases = ReleasesJson();
	auto       table    = TableJson();
	json hello{
		{"node", m_options.config.id},
		{"machine", m_options.config.machine},
		{"node_protocol", proto::kNodeProtocol},
		{"build", m_options.build},
		{"pid", static_cast<int>(::getpid())},
		{"releases", releases},
		{"processes", table["processes"]},
		{"port_pool", table["port_pool"]},
	};
	AddSystem(hello);
	return hello;
}

void Supervisor::Emit(const std::string& op, const json& body)
{
	if (m_on_event) {
		m_on_event(op, body);
	}
}

Supervisor::Result Supervisor::StartProcess(const json& request)
{
	if (m_installation && !m_installation->issuing) {
		return Result{false, true, "Installation restart in progress"};
	}
	Result r;
	r.refused = true;
	if (m_shutting_down) {
		r.message = "hs-node is shutting down";
		return r;
	}
	const auto name = request.value("name", std::string());
	if (!ValidProcessName(name)) {
		r.message = "name is missing or not a process name";
		return r;
	}
	auto* p = Find(name);
	if (request.contains("bin")) {
		json spec_json = request;
		for (const auto* meta : {"op", "actor", "node"}) {
			spec_json.erase(meta);
		}
		ProcessSpec spec;
		std::string error;
		if (!ParseLinkSpec(spec_json, spec, error)) {
			r.message = error;
			return r;
		}
		if (p && !p->dynamic) {
			r.message = fmt::format("{} is configured in hailstorm.json: it is started as configured, not replaced", name);
			return r;
		}
		if (p && p->pid) {
			r.message = fmt::format("{} is running (pid {}): stop it first", name, p->pid);
			return r;
		}
		if (p) {
			p->spec    = spec;
			p->dynamic = true;
		}
		else {
			p          = &Add(spec);
			p->dynamic = true;
		}
	}
	if (!p) {
		r.message = fmt::format("no process {} here", name);
		return r;
	}
	if (p->pid) {
		r.message = fmt::format("{} is running (pid {})", name, p->pid);
		return r;
	}
	p->policy.Reset();
	p->stop_requested = false;
	p->auto_restart   = false; // a start asked for, even during the policy's back-off: proc.started's restart is false
	std::string error;
	if (!TryStart(*p, error)) {
		p->state  = "stopped";
		p->detail = fmt::format("cannot start: {}", error);
		m_pool.Give(p->spec.name);
		Persist();
		r.refused = false;
		r.message = error;
		return r;
	}
	r.ok      = true;
	r.refused = false;
	r.body    = ProcJson(*p);
	return r;
}

void Supervisor::StopProcess(const json& request, Done done)
{
	if (m_installation && !m_installation->issuing) {
		done(Result{false, true, "Installation restart in progress"});
		return;
	}
	Result     r;
	r.refused        = true;
	const auto name  = request.value("name", std::string());
	auto*      p     = Find(name);
	if (!p) {
		r.message = fmt::format("no process {} here", name);
		done(std::move(r));
		return;
	}
	const auto sig = ParseSignal(request.contains("signal") && request["signal"].is_string() ? request["signal"].get<std::string>() : "");
	if (!sig) {
		r.message = "signal must be TERM, INT, KILL, HUP, QUIT or NONE";
		done(std::move(r));
		return;
	}
	int timeout_s = p->spec.stop_timeout_s;
	if (request.contains("timeout_s")) {
		if (!request["timeout_s"].is_number_integer() || request["timeout_s"].get<int>() < 1 || request["timeout_s"].get<int>() > 3600) {
			r.message = "timeout_s must be 1 to 3600";
			done(std::move(r));
			return;
		}
		timeout_s = request["timeout_s"].get<int>();
	}
	// H5-6: "pid" names the run the asker means (a zone host's hello); another run, or none, is refused, so a stop
	// without a signal never lands on a process the asker's host.shutdown does not reach
	if (request.contains("pid")) {
		const int want = request["pid"].is_number_integer() ? request["pid"].get<int>() : -1;
		if (want <= 0 || want != p->pid) {
			r.message = fmt::format("{} runs pid {}, not {}", name, p->pid, request["pid"].dump());
			done(std::move(r));
			return;
		}
	}
	// H5-6: "ack": answered once the stop is under way (state stopping), not when the process has gone; the asker
	// then ends it its own way (host.shutdown) and may wait for the exit with a second proc.stop
	const bool ack = request.contains("ack") && request["ack"].is_boolean() && request["ack"].get<bool>();
	if (!p->pid) {
		const auto was = p->state;
		p->state  = "stopped";
		p->detail = "stopped";
		m_pool.Give(p->spec.name);
		Persist();
		r.ok      = true;
		r.refused = false;
		r.body    = json{{"name", name}, {"state", "stopped"}, {"was", was}};
		done(std::move(r));
		return;
	}
	if (!p->stop_requested) {
		LogInfo("[{}] pid [{}]: {} (SIGKILL after [{}] s)", name, p->pid,
			*sig ? SignalName(*sig) : std::string("no signal, its own shutdown"), timeout_s);
		p->stop_requested = true;
		p->stop_signalled = *sig != 0;
		p->state          = "stopping";
		p->stop_deadline  = NowMs() + uint64_t(timeout_s) * 1000;
		if (*sig) {
#ifdef _WIN32
			if (*sig == SIGKILL) p->child->Kill();
			else p->child->Stop();
#else
			::kill(p->pid, *sig);
#endif
		}
		Persist();
	}
	else if (!p->stop_signalled && *sig) {
		// a stop without a signal (H5-6: the host's own shutdown was asked) and now one with: the asker's way failed
		LogInfo("[{}] pid [{}]: {} (the stop without a signal is still waiting)", name, p->pid, SignalName(*sig));
		p->stop_signalled = true;
#ifdef _WIN32
		if (*sig == SIGKILL) p->child->Kill();
		else p->child->Stop();
#else
		::kill(p->pid, *sig);
#endif
		Persist();
	}
	if (ack) {
		r.ok      = true;
		r.refused = false;
		r.body    = json{{"name", name}, {"state", p->state}, {"pid", p->pid}, {"ack", true}};
		done(std::move(r));
		return;
	}
	p->stop_waiters.push_back(std::move(done));
}

// Check the selected run on the owning loop immediately before signalling it.
// The normal restart command intentionally starts stopped entries too.
void Supervisor::RestartZone(const json& request, Done done)
{
	const auto field = [&](const char* key) -> int64_t {
		if (!request.contains(key) || !request[key].is_number_integer() || request[key] <= 0 || request[key] > INT64_MAX) return 0;
		return request[key].get<int64_t>();
	};
	const auto name = request.contains("name") && request["name"].is_string() ? request["name"].get<std::string>() : "";
	const auto* p = Find(name);
	const auto now = UnixNow();
	const auto due = field("restart_at");
	if (!p || p->spec.kind != "zonehost" || p->state != "running" || !p->host_ready || p->stop_requested ||
	    p->restart_at_ms || !p->pid || field("pid") != p->pid || field("started_at") != p->started_unix ||
	    !due || now < due || now - due > 30) {
		Result r;
		r.refused = true;
		r.message = "scheduled zone run changed, unavailable or outside the restart window";
		done(std::move(r));
		return;
	}
	// The zone signal handler saves players on their owning threads.
	RestartProcess(json{{"name", name}, {"signal", "TERM"}, {"timeout_s", 120}}, std::move(done));
}

void Supervisor::RestartInstallation(const json& request, Done done)
{
	const auto now = UnixNow();
	const auto members = InstallationMembers(TableJson().at("processes"));
	if (m_installation || m_shutting_down || members.is_null() || !request.contains("name") ||
	    request.at("name") != InstallationTarget || !request.contains("members") || request.at("members") != members ||
	    !request.contains("restart_at") || !request.at("restart_at").is_number_integer() ||
	    request.at("restart_at") > now || request.at("restart_at") < now - 30 ||
	    std::any_of(m_procs.begin(), m_procs.end(), [](const auto& p) { return p->restart_at_ms || p->stop_requested; })) {
		done(Result{false, true, "Installation changed, busy or outside restart window"});
		return;
	}
	// A running image may have been moved or removed after startup.
	// Avoid taking down the installation if a replacement is already missing.
	for (const auto& m : members) {
		const auto* p = Find(m.at("name").get<std::string>());
		auto bin = BinPath(p->spec);
#ifdef _WIN32
		if (fs::path(bin).extension().empty()) bin += ".exe";
		std::error_code ec;
		const bool available = fs::is_regular_file(bin, ec);
#else
		const bool available = ::access(bin.c_str(), X_OK) == 0;
#endif
		if (!available) {
			done(Result{false, true, "A game executable is unavailable"});
			return;
		}
	}
	m_installation = std::make_unique<Installation>();
	m_installation->members = members;
	m_installation->done = std::move(done);
	AdvanceInstallation();
}

// Tick after reaping a complete wave. Keep world available until zones have
// saved, then stop world and ancillary services. Restore in supervisor order
// even on partial failure, using the original specs and their 'after' gates.
void Supervisor::AdvanceInstallation()
{
	auto& run = *m_installation;
	if (run.pending) return;
	if (m_shutting_down) {
		m_installation.reset();
		return;
	}
	while (run.phase < 3 && !run.failed) {
		const int wave = run.phase++;
		for (const auto& m : run.members) {
			const auto name = m.at("name").get<std::string>();
			if (std::find(run.stopped.begin(), run.stopped.end(), name) != run.stopped.end()) continue;
			const auto* p = Find(name);
			if (!p || p->state != "running" || p->pid != m.at("pid") || p->started_unix != m.at("started_at")) {
				run.failed = true;
				break;
			}
		}
		if (run.failed) break;
		for (const auto& m : run.members) {
			const int group = m.at("role") == "zonehost" ? 0 : m.at("role") == "world" ? 2 : 1;
			if (group != wave) continue;
			const auto name = m.at("name").get<std::string>();
			++run.pending;
			run.issuing = true;
			StopProcess({{"name", name}, {"pid", m.at("pid")}, {"signal", "TERM"}, {"timeout_s", wave ? 30 : 120}},
				[&run, name](Result r) {
					--run.pending;
					if (!r.ok || r.body.at("state") != "stopped") {
						run.failed = true;
						return;
					}
					run.stopped.push_back(name);
					const auto& exit = r.body.at("exit");
					if (exit.at("status") != 0 && exit.at("signal") != SIGTERM) run.failed = true;
				});
			run.issuing = false;
		}
		if (run.pending) return;
	}
	if (!run.deadline) {
		run.deadline = NowMs() + 90000;
		for (const auto& m : run.members) {
			const auto name = m.at("name").get<std::string>();
			if (std::find(run.stopped.begin(), run.stopped.end(), name) == run.stopped.end()) continue;
			auto* p = Find(name);
			if (!p || p->state != "stopped" || p->pid) {
				run.failed = true;
				continue;
			}
			// StartProcess queues dependencies that are not ready yet.
			run.issuing = true;
			if (!StartProcess({{"name", name}}).ok) run.failed = true;
			run.issuing = false;
		}
	}
	for (const auto& m : run.members) {
		const auto* p = Find(m.at("name").get<std::string>());
		if (p && p->state == "running" && p->ready && p->pid && p->pid != m.at("pid")) continue;
		if (!run.failed && NowMs() < run.deadline && p && (p->state == "waiting" || p->state == "running")) return;
		run.failed = true;
	}
	auto completed = std::move(m_installation);
	if (completed->failed) completed->done(Result{false, false, "Incomplete restart. Verify all game processes."});
	else completed->done(Result{true, false, {}, {{"state", "running"}}});
}

void Supervisor::RestartProcess(const json& request, Done done)
{
	if (m_installation && !m_installation->issuing) {
		done(Result{false, true, "Installation restart in progress"});
		return;
	}
	Result     r;
	r.refused       = true;
	const auto name = request.value("name", std::string());
	auto*      p    = Find(name);
	if (m_shutting_down) {
		r.message = "hs-node is shutting down";
		done(std::move(r));
		return;
	}
	if (!p) {
		r.message = fmt::format("no process {} here", name);
		done(std::move(r));
		return;
	}
	std::string release;
	if (request.contains("service_release")) {
		// Deployment can only select another signed build of the same
		// configured login/UCS service. Keep its args, environment and policy.
		const auto bin = fs::path(p->spec.bin).filename().string();
		if (!request["service_release"].is_string() || p->dynamic ||
		    (bin != "ucs" && bin != "loginserver") || request.contains("delay_ms")) {
			r.message = "service_release requires an immediate login or UCS restart";
			done(std::move(r));
			return;
		}
		release = request["service_release"].get<std::string>();
		if (!VerifyRelease(release, r.message)) {
			done(std::move(r));
			return;
		}
	}
	if (request.contains("delay_ms")) {
		const auto& d = request["delay_ms"];
		if (!d.is_number_integer() || d.get<int64_t>() < 0 || d.get<int64_t>() > 10000) {
			r.message = "delay_ms must be 0 to 10000";
			done(std::move(r));
			return;
		}
		if (d.get<int64_t>() > 0) {
			// answered now; Tick restarts it later (the asker may be the process itself: hs-control restarting
			// hs-control gets its reply and audit row out first)
			p->restart_at_ms = NowMs() + uint64_t(d.get<int64_t>());
			r.ok      = true;
			r.refused = false;
			r.body    = ProcJson(*p);
			r.body["restart_in_ms"] = d.get<int64_t>();
			done(std::move(r));
			return;
		}
	}
	auto restart = [this, name, release]() {
		auto* entry = Find(name);
		if (!entry || release.empty() || entry->pid) {
			return StartProcess(json{{"name", name}});
		}
		const auto previous = entry->spec;
		entry->spec.release = release;
		entry->spec.bin = fs::path(previous.bin).filename().string();
		auto result = StartProcess(json{{"name", name}});
		if (!result.ok) {
			entry->spec = previous;
			StartProcess(json{{"name", name}});
		}
		return result;
	};
	if (!p->pid) {
		done(restart());
		return;
	}
	json stop{{"name", name}};
	for (const auto* k : {"signal", "timeout_s"}) {
		if (request.contains(k)) {
			stop[k] = request[k];
		}
	}
	// the stop's answer starts it again: hs-node does both, so the asker need not outlive the stop
	StopProcess(stop, [restart, done = std::move(done)](Result stopped) mutable {
		if (!stopped.ok) {
			done(std::move(stopped));
			return;
		}
		auto started = restart();
		if (started.ok) {
			started.body["stopped"] = stopped.body.value("exit", json());
		}
		done(std::move(started));
	});
}

Supervisor::Result Supervisor::FetchRelease(const json& request)
{
	Result     r;
	r.refused      = true;
	const auto sha = request.value("sha", std::string());
	// a release folder's whole name (a dev release's "<sha>-dev-<stamp>" too, D5-6a's stage), or a sha prefix
	const bool whole = hs::release::IsReleaseName(sha);
	if (!whole && (sha.size() < 7 || sha.find_first_not_of("0123456789abcdef") != std::string::npos)) {
		r.message = "sha must be 7 to 40 lower-case hex digits, or a release folder's name";
		return r;
	}
	std::vector<std::string> found;
	std::error_code          ec;
	for (fs::directory_iterator it(fs::path(m_options.server_dir) / "releases", ec), end; !ec && it != end; it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (hs::release::IsReleaseName(name) && (whole ? name == sha : name.rfind(sha, 0) == 0)) {
			found.push_back(name);
		}
	}
	if (found.size() != 1) {
		r.message = found.empty() ? fmt::format("release {} is not on this machine; fetching from hs-control comes with several machines (D5-15)", sha)
		                          : fmt::format("{} names {} releases", sha, found.size());
		return r;
	}
	std::string error;
	m_verified_releases.erase(found[0]);
	if (!VerifyRelease(found[0], error)) {
		r.refused = false;
		r.message = error;
		return r;
	}
	r.ok      = true;
	r.refused = false;
	r.body    = json{{"release", found[0]}, {"verified", true}};
	return r;
}

void Supervisor::MarkReady(const std::string& name)
{
	if (auto* p = Find(name)) {
		p->host_ready = true;
	}
}

Supervisor::Result Supervisor::MarkHostReady(const json& request)
{
	Result     r;
	r.refused       = true;
	const auto name = request.value("name", std::string());
	const int  pid  = request.contains("pid") && request["pid"].is_number_integer() ? request["pid"].get<int>() : 0;
	auto*      p    = Find(name);
	if (!p) {
		r.message = fmt::format("no process {} here", name);
		return r;
	}
	if (p->spec.kind != "zonehost") {
		r.message = fmt::format("{} is not a zone host (kind {})", name, p->spec.kind.empty() ? "none" : p->spec.kind);
		return r;
	}
	if (p->pid == 0 || pid != p->pid) {
		r.message = fmt::format("{} runs pid {}, not {}: a hello of an earlier run", name, p->pid, pid);
		return r;
	}
	if (!p->host_ready) {
		LogInfo("[{}] pid [{}] said hello to hs-control: an exit attributed to a zone is not counted from now", name, pid);
		p->host_ready = true;
		Persist();
	}
	r.ok      = true;
	r.refused = false;
	r.body    = json{{"name", name}, {"pid", pid}, {"host_ready", true}};
	return r;
}

void Supervisor::Shutdown(std::function<void()> done)
{
	m_shutting_down = true;
	m_shutdown_done = std::move(done);
	const auto now  = NowMs();
	for (auto it = m_procs.rbegin(); it != m_procs.rend(); ++it) {
		auto& p = **it;
		if (p.pid) {
			if (!p.stop_requested) {
				LogInfo("[{}] pid [{}]: SIGTERM (shutdown)", p.spec.name, p.pid);
#ifdef _WIN32
				p.child->Stop();
#else
				::kill(p.pid, SIGTERM);
#endif
				p.stop_requested = true;
				p.stop_signalled = true;
				p.stop_deadline  = now + uint64_t(p.spec.stop_timeout_s) * 1000;
			}
			else if (!p.stop_signalled) {
				// a stop without a signal (a zone host's host.shutdown) is waiting: hs-node's own shutdown does not
				// wait on the asker, it sends SIGTERM (every zone saves) and keeps the earlier deadline
				LogInfo("[{}] pid [{}]: SIGTERM (shutdown; its stop without a signal was still waiting)", p.spec.name, p.pid);
#ifdef _WIN32
				p.child->Stop();
#else
				::kill(p.pid, SIGTERM);
#endif
				p.stop_signalled = true;
			}
			p.state = "stopping";
		}
		else if (p.state == "backoff" || p.state == "waiting") {
			p.state  = "stopped";
			p.detail = "hs-node stopped";
		}
	}
	Persist();
}

void Supervisor::Persist() const
{
	json procs = json::array();
	for (const auto& up : m_procs) {
		const auto& p     = *up;
		const auto  lease = m_pool.Held(p.spec.name);
		procs.push_back(json{
			{"spec", SpecJson(p.spec)},
			{"dynamic", p.dynamic},
			{"state", p.state},
			{"detail", p.detail},
			{"pid", p.pid},
			{"started_ms", p.started_ms},
			{"started_unix", p.started_unix},
			{"next_start_ms", p.next_start_ms},
			{"stop_requested", p.stop_requested},
			{"stop_signalled", p.stop_signalled},
			{"auto_restart", p.auto_restart},
			{"stop_deadline", p.stop_deadline},
			{"ready", p.ready},
			{"host_ready", p.host_ready},
			{"wd_fd", p.wd_fd},
			{"wd_armed", p.wd.Armed()},
			{"restarts", p.restarts},
			{"policy", p.policy.Json()},
			{"stack_path", p.stack_path},
			{"crash_id", p.crash_id},
			{"ports_low", lease ? lease->low : 0},
			{"last_exit", p.last_exit},
		});
	}
	const json table{
		{"format", 1},
		{"node", m_options.config.id},
		{"hs_node_pid", static_cast<int>(::getpid())},
		{"build", m_options.build},
		{"written_ms", NowMs()},
		{"processes", procs},
	};
	if (!WriteAtomic(NodeJsonPath(m_options.state_dir), table.dump(1, '\t'))) {
		LogError("Cannot write [{}]", NodeJsonPath(m_options.state_dir));
	}
}

bool Supervisor::LoadTable(std::string& error)
{
#ifdef _WIN32
	error = "in-place supervisor re-exec is unavailable on Windows; stop and restart the node";
	return false;
#else
	const auto path = NodeJsonPath(m_options.state_dir);
	const auto j    = json::parse(ReadText(path), nullptr, false);
	if (j.is_discarded() || !j.is_object() || j.value("format", 0) != 1 || !j.contains("processes") || !j["processes"].is_array()) {
		error = fmt::format("{} is not a format 1 process table", path);
		return false;
	}
	for (const auto& e : j["processes"]) {
		ProcessSpec spec;
		std::string spec_error;
		if (!e.contains("spec") || !ParseSpec(e["spec"], spec, spec_error)) {
			LogWarning("node.json: an entry is skipped: {}", spec_error);
			continue;
		}
		auto& p          = Find(spec.name) ? *Find(spec.name) : Add(spec);
		p.dynamic        = e.value("dynamic", false);
		p.state          = e.value("state", std::string("stopped"));
		p.detail         = e.value("detail", std::string());
		p.pid            = e.value("pid", 0);
		p.started_ms     = e.value("started_ms", uint64_t(0));
		p.started_unix   = e.value("started_unix", int64_t(0));
		p.next_start_ms  = e.value("next_start_ms", uint64_t(0));
		p.stop_requested = e.value("stop_requested", false);
		p.stop_signalled = e.value("stop_signalled", p.stop_requested); // an older table: its stops sent their signal
		p.auto_restart   = e.value("auto_restart", false);
		p.stop_deadline  = e.value("stop_deadline", uint64_t(0));
		p.ready          = e.value("ready", false);
		p.host_ready     = e.value("host_ready", false);
		p.restarts       = e.value("restarts", 0);
		const auto saved_stack_path = e.value("stack_path", std::string());
		const auto saved_crash_id = e.value("crash_id", std::string());
		if (hs::crash::StackPathMatchesState(m_options.state_dir, saved_stack_path, saved_crash_id)) {
			p.stack_path = saved_stack_path;
			p.crash_id = saved_crash_id;
		} else {
			p.stack_path.clear();
			p.crash_id.clear();
		}
		p.last_exit      = e.contains("last_exit") ? e["last_exit"] : json();
		p.policy.Load(e.contains("policy") ? e["policy"] : json());
		if (const int low = e.value("ports_low", 0); low && !m_pool.Restore(spec.name, low)) {
			LogWarning("[{}] port block from [{}] is not in this pool any more", spec.name, low);
		}
		const int wd_fd = e.value("wd_fd", -1);
		if (p.pid > 0) {
			int         st = 0;
			const pid_t r  = ::waitpid(p.pid, &st, WNOHANG);
			if (r == 0) {
				if (wd_fd >= 0 && ::fcntl(wd_fd, F_GETFD) >= 0) {
					::fcntl(wd_fd, F_SETFD, FD_CLOEXEC);
					p.wd_fd = wd_fd;
					if (e.value("wd_armed", false)) {
						p.wd.OnByte(tickpage::MonotonicMs()); // armed again from now
					}
					WatchFd(p);
				}
				LogInfo("[{}] pid [{}] carried over the re-exec ({})", spec.name, p.pid, p.state);
			}
			else if (r == p.pid) {
				p.wd_fd = wd_fd >= 0 && ::fcntl(wd_fd, F_GETFD) >= 0 ? wd_fd : -1;
				LogInfo("[{}] pid [{}] ended during the re-exec", spec.name, p.pid);
				HandleExit(p, st);
			}
			else {
				LogWarning("[{}] pid [{}] in node.json is not a child of this hs-node: forgotten", spec.name, p.pid);
				p.pid           = 0;
				p.state         = "backoff";
				p.next_start_ms = 0;
			}
		}
	}
	LogInfo("Process table resumed from [{}]: [{}] entries", path, m_procs.size());
	return true;
#endif
}

bool Supervisor::ReExec(const std::vector<std::string>& argv, std::string& error)
{
	if (m_installation && !m_installation->issuing) {
		error = "Installation restart in progress";
		return false;
	}
#ifdef _WIN32
	error = "in-place supervisor re-exec is unavailable on Windows; stop and restart the node";
	return false;
#else
	if (argv.empty()) {
		error = "no binary";
		return false;
	}
	const auto& bin = argv[0];
	if (::access(bin.c_str(), X_OK) != 0) {
		error = fmt::format("{} is not an executable file", bin);
		return false;
	}
	// the new binary must answer --node-protocol (a number) within 5 s: an old or broken file is never exec'd
	{
		int out[2];
		if (::pipe2(out, O_CLOEXEC) != 0) {
			error = fmt::format("pipe: {}", std::strerror(errno));
			return false;
		}
		const pid_t pid = ::fork();
		if (pid == 0) {
			::dup2(out[1], 1);
			const int devnull = ::open("/dev/null", O_WRONLY);
			if (devnull >= 0) {
				::dup2(devnull, 2);
			}
			const char* args[] = {bin.c_str(), "--node-protocol", nullptr};
			::execv(bin.c_str(), const_cast<char* const*>(args));
			::_exit(127);
		}
		::close(out[1]);
		std::string text;
		const auto  until = NowMs() + 5000;
		for (;;) {
			pollfd pfd{out[0], POLLIN, 0};
			const auto left = until > NowMs() ? int(until - NowMs()) : 0;
			if (left == 0 || ::poll(&pfd, 1, left) <= 0) {
				break;
			}
			char       buf[64];
			const auto n = ::read(out[0], buf, sizeof(buf));
			if (n <= 0) {
				break;
			}
			text.append(buf, size_t(n));
		}
		::close(out[0]);
		int st = 0;
		if (pid > 0 && ::waitpid(pid, &st, WNOHANG) == 0) {
			::kill(pid, SIGKILL);
			::waitpid(pid, &st, 0);
		}
		int        protocol = 0;
		const auto first    = text.find_first_not_of(" \r\n\t");
		if (first != std::string::npos) {
			protocol = std::atoi(text.c_str() + first);
		}
		if (pid < 0 || protocol < 1) {
			error = fmt::format("{} --node-protocol did not answer a node protocol", bin);
			return false;
		}
		LogInfo("Re-exec: [{}] speaks node protocol [{}] (this build [{}])", bin, protocol, proto::kNodeProtocol);
	}
	Persist();
	std::vector<int> kept;
	for (const auto& p : m_procs) {
		if (p->wd_fd >= 0) {
			::fcntl(p->wd_fd, F_SETFD, 0); // the new image watches them again
			kept.push_back(p->wd_fd);
		}
	}
	std::vector<std::string> args = argv;
	std::vector<char*>       c_argv;
	for (auto& a : args) {
		c_argv.push_back(a.data());
	}
	c_argv.push_back(nullptr);
	LogInfo("Re-exec: [{}] (pid [{}] kept; [{}] children stay ours)", bin, ::getpid(),
		std::count_if(m_procs.begin(), m_procs.end(), [](const auto& p) { return p->pid != 0; }));
	EQEmuLogSys::Instance()->CloseFileLogs();
	::execve(bin.c_str(), c_argv.data(), environ);
	error = fmt::format("execve {}: {}", bin, std::strerror(errno));
	for (int fd : kept) {
		::fcntl(fd, F_SETFD, FD_CLOEXEC);
	}
	EQEmuLogSys::Instance()->StartFileLogs();
	return false;
#endif
}

json Supervisor::LastExit(const std::string& name) const
{
	const auto* p = Find(name);
	return p ? p->last_exit : json();
}

int Supervisor::Pid(const std::string& name) const
{
	const auto* p = Find(name);
	return p ? p->pid : 0;
}

} // namespace hs::node
