#include "hs-control/quests/source.h"

#ifdef __linux__
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace hs::control::quests {

std::string RunSource(const std::string& helper, const std::string& kind,
					  const std::string& repo, const std::string& ref, bool legacy) {
#ifdef __linux__
	using Clock = std::chrono::steady_clock;
	constexpr std::size_t kMax = 16u * 1024u * 1024u;
	if (helper.empty() || helper.front() != '/') return {};
	for (const auto* s : {&helper, &kind, &repo, &ref})
		if (s->find('\0') != std::string::npos) return {};

	struct Guard {
		int fd[2] = {-1, -1};
		pid_t pid = -1;
		bool ok = false;
		posix_spawn_file_actions_t fa;
		posix_spawnattr_t at;
		bool hasFa = false, hasAt = false;
		~Guard() {
			for (int f : fd) if (f >= 0) ::close(f);
			if (hasFa) ::posix_spawn_file_actions_destroy(&fa);
			if (hasAt) ::posix_spawnattr_destroy(&at);
			if (pid <= 0) return;
			if (!ok) ::kill(-pid, SIGKILL);  // before reap: pgid still reserved
			while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
		}
	} g;

	if (::pipe2(g.fd, O_CLOEXEC) != 0) return {};
	for (int& f : g.fd) {
		if (f > 2) continue;
		const int moved = ::fcntl(f, F_DUPFD_CLOEXEC, 3);
		if (moved < 0) return {};
		::close(f);
		f = moved;
	}
	const int fl = ::fcntl(g.fd[0], F_GETFL);
	if (fl < 0 || ::fcntl(g.fd[0], F_SETFL, fl | O_NONBLOCK) != 0) return {};

	if (::posix_spawn_file_actions_init(&g.fa) != 0) return {};
	g.hasFa = true;
	if (::posix_spawn_file_actions_adddup2(&g.fa, g.fd[1], 1) != 0 ||
		::posix_spawn_file_actions_addopen(&g.fa, 0, "/dev/null", O_RDONLY, 0) != 0 ||
		::posix_spawn_file_actions_addopen(&g.fa, 2, "/dev/null", O_WRONLY, 0) != 0)
		return {};
#ifdef __GLIBC__
#if __GLIBC_PREREQ(2, 34)
	if (::posix_spawn_file_actions_addclosefrom_np(&g.fa, 3) != 0) return {};
#endif
#endif
	if (::posix_spawnattr_init(&g.at) != 0) return {};
	g.hasAt = true;
	if (::posix_spawnattr_setflags(&g.at, POSIX_SPAWN_SETPGROUP) != 0 ||
		::posix_spawnattr_setpgroup(&g.at, 0) != 0)
		return {};

	const char* argvc[] = {"python3", "-I", "-B", helper.c_str(), "--dashboard",
						   kind.c_str(), repo.c_str(), ref.c_str(),
						   legacy ? "--windows-1252" : nullptr, nullptr};
	const char* servicePath = std::getenv("PATH");
	std::string path = servicePath ? std::string("PATH=") + servicePath : std::string();
	char lang[] = "LANG=C.UTF-8";
	char* env[] = {lang, servicePath ? path.data() : nullptr, nullptr};

	pid_t pid = -1;
	if (::posix_spawnp(&pid, "python3", &g.fa, &g.at,
					   const_cast<char* const*>(argvc), env) != 0)
		return {};
	g.pid = pid;
	::close(g.fd[1]);
	g.fd[1] = -1;

	std::string out;
	std::array<char, 8192> buf;
	bool eof = false, exited = false;
	const auto deadline = Clock::now() + std::chrono::seconds(180);

	while (Clock::now() < deadline) {
		if (!exited) {
			siginfo_t si{};
			if (::waitid(P_PID, pid, &si, WEXITED | WNOHANG | WNOWAIT) != 0) {
				if (errno != EINTR) return {};
			} else if (si.si_pid == pid) {
				if (si.si_code != CLD_EXITED || si.si_status != 0) return {};
				exited = true;
			}
		}
		if (exited && eof) {
			if (out.empty()) return {};
			g.ok = true;
			return out;
		}
		pollfd p{eof ? -1 : g.fd[0], POLLIN, 0};
		const int ready = ::poll(&p, 1, 20);
		if (ready < 0 && errno != EINTR) return {};
		if (ready <= 0) continue;
		const ssize_t n = ::read(g.fd[0], buf.data(), buf.size());
		if (n > 0) {
			if (static_cast<std::size_t>(n) > kMax - out.size()) return {};
			out.append(buf.data(), static_cast<std::size_t>(n));
		} else if (n == 0) {
			eof = true;
		} else if (errno != EINTR && errno != EAGAIN) {
			return {};
		}
	}
	return {};
#else
	(void)helper; (void)kind; (void)repo; (void)ref; (void)legacy;
	return {};
#endif
}

}  // namespace hs::control::quests
