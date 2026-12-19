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
#include "common/content_git.h"

#include "fmt/format.h"

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace hs::content {

GitCommitArgv CommitArgv(const std::string& dir, bool identity)
{
	GitCommitArgv a;
	a.add = {"git", "-C", dir, "add", "-A", "--", ".", ":(exclude,glob)**/.*.tmp"};
	a.staged = {"git", "-C", dir, "diff", "--cached", "--quiet"};
	a.commit = {"git", "-C", dir};
	if (!identity) {
		a.commit.insert(a.commit.end(), {"-c", "user.name=Hailstone Server", "-c", "user.email=hailstone-server@localhost"});
	}
	a.commit.insert(a.commit.end(), {"commit", "-q", "-F", "-"});
	return a;
}

#ifdef _WIN32

int RunArgv(const std::vector<std::string>& argv, const std::string& input, std::string& output, std::string& error)
{
	(void) argv;
	(void) input;
	output.clear();
	error = "running git is not built on Windows";
	return -1;
}

#else

int RunArgv(const std::vector<std::string>& argv, const std::string& input, std::string& output, std::string& error)
{
	output.clear();
	if (argv.empty()) {
		error = "nothing to run";
		return -1;
	}
	// everything the child needs is made before fork: after it, only async-signal-safe calls
	std::vector<char*> args;
	args.reserve(argv.size() + 1);
	for (const auto& a : argv) {
		args.push_back(const_cast<char*>(a.c_str()));
	}
	args.push_back(nullptr);

	// stdin over a socket pair, so a child that exits early gives EPIPE (MSG_NOSIGNAL), never SIGPIPE in world
	int in[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in) != 0) {
		error = fmt::format("socketpair: {}", std::strerror(errno));
		return -1;
	}
	int out[2];
	if (pipe2(out, O_CLOEXEC) != 0) {
		error = fmt::format("pipe: {}", std::strerror(errno));
		close(in[0]);
		close(in[1]);
		return -1;
	}
	// a world started with stdin, stdout or stderr closed can be given 0, 1 or 2 here: dup2 of a descriptor onto
	// itself would keep its close-on-exec flag (git would start with it closed), and one could be overwritten before
	// it is copied. Every one is moved above 2 first.
	for (int* fd : {&in[0], &in[1], &out[0], &out[1]}) {
		if (*fd > 2) {
			continue;
		}
		const int moved = fcntl(*fd, F_DUPFD_CLOEXEC, 3);
		if (moved < 0) {
			error = fmt::format("fcntl: {}", std::strerror(errno));
			for (int c : {in[0], in[1], out[0], out[1]}) {
				close(c);
			}
			return -1;
		}
		close(*fd);
		*fd = moved;
	}
	long max_fd = sysconf(_SC_OPEN_MAX);
	if (max_fd < 0 || max_fd > 65536) {
		max_fd = 65536;
	}

	const pid_t pid = fork();
	if (pid < 0) {
		error = fmt::format("fork: {}", std::strerror(errno));
		close(in[0]);
		close(in[1]);
		close(out[0]);
		close(out[1]);
		return -1;
	}
	if (pid == 0) {
		dup2(in[1], 0);
		dup2(out[1], 1);
		dup2(out[1], 2);
		for (long fd = 3; fd < max_fd; ++fd) {
			close(static_cast<int>(fd));
		}
		signal(SIGPIPE, SIG_DFL);
		execvp(args[0], args.data());
		_exit(127);
	}
	close(in[1]);
	close(out[1]);

	size_t sent = 0;
	while (sent < input.size()) {
		const auto n = send(in[0], input.data() + sent, input.size() - sent, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			break; // the child stopped reading: its exit code tells
		}
		sent += static_cast<size_t>(n);
	}
	shutdown(in[0], SHUT_WR);

	char buf[4096];
	for (;;) {
		const auto n = read(out[0], buf, sizeof(buf));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		if (output.size() < 64 * 1024) {
			output.append(buf, static_cast<size_t>(n));
		}
	}
	close(out[0]);
	close(in[0]);

	int status = 0;
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) {
			error = fmt::format("waitpid: {}", std::strerror(errno));
			return -1;
		}
	}
	if (!WIFEXITED(status)) {
		error = fmt::format("{} did not exit normally", argv[0]);
		return -1;
	}
	const int code = WEXITSTATUS(status);
	if (code == 127) {
		error = fmt::format("{} could not be run (not installed?)", argv[0]);
	}
	return code;
}

#endif

bool GitCommit(const std::string& dir, const std::string& message, GitCommitResult& result, std::string& error)
{
	result = {};
	std::string out;
	// a server often has no git identity of its own: commit as the server then, keeping one that is set
	const int  has   = RunArgv({"git", "-C", dir, "config", "user.email"}, "", out, error);
	if (has < 0 || has == 127) {
		return false;
	}
	const auto argv  = CommitArgv(dir, has == 0);

	int rc = RunArgv(argv.add, "", out, error);
	if (rc != 0) {
		if (error.empty()) {
			error = fmt::format("git add failed ({}): {}", rc, out);
		}
		return false;
	}
	rc = RunArgv(argv.staged, "", out, error);
	if (rc == 0) {
		result.nothing = true;
		return true;
	}
	if (rc != 1) {
		if (error.empty()) {
			error = fmt::format("git diff --cached failed ({}): {}", rc, out);
		}
		return false;
	}
	rc = RunArgv(argv.commit, message, result.output, error);
	if (rc != 0) {
		if (error.empty()) {
			error = fmt::format("git commit failed ({}): {}", rc, result.output);
		}
		return false;
	}
	result.committed = true;
	return true;
}

} // namespace hs::content
