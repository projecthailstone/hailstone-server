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
#include "hs-control/crash_alert_watcher.h"

#include "common/eqemu_logsys.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace hs::control {

CrashAlertWatcher::CrashAlertWatcher(CrashAlertWatcherSettings settings) : m_settings(std::move(settings))
{
}

CrashAlertWatcher::~CrashAlertWatcher()
{
	Stop();
}

bool CrashAlertWatcher::Start()
{
#ifdef _WIN32
	return false;
#else
	if (m_settings.python.empty() || m_settings.helper_script.empty() || m_settings.crash_directory.empty() ||
		m_settings.receipt_database.empty() || m_settings.destination_file.empty()) {
		return false;
	}
	std::error_code ec;
	if (!std::filesystem::is_regular_file(m_settings.helper_script, ec) || ec) {
		LogWarning("Crash alert helper is unavailable; automatic report delivery is disabled");
		return false;
	}
	std::lock_guard lock(m_mutex);
	if (m_started) return false;
	m_stop = false;
	try {
		m_thread = std::thread([this] { Run(); });
	}
	catch (const std::system_error&) {
		return false;
	}
	m_started = true;
	return true;
#endif
}

void CrashAlertWatcher::Stop()
{
#ifndef _WIN32
	{
		std::lock_guard lock(m_mutex);
		if (!m_started) return;
		m_stop = true;
	}
	m_cv.notify_all();
	if (m_thread.joinable()) m_thread.join();
	{
		std::lock_guard lock(m_mutex);
		m_child_pid = -1;
		m_started = false;
	}
#endif
}

void CrashAlertWatcher::WaitFor(std::chrono::milliseconds duration)
{
	std::unique_lock lock(m_mutex);
	m_cv.wait_for(lock, duration, [this] { return m_stop; });
}

void CrashAlertWatcher::Run()
{
#ifndef _WIN32
	const auto spawn_helper = [this](pid_t& pid) {
		std::vector<std::string> arguments{
			m_settings.python,
			m_settings.helper_script,
			m_settings.crash_directory,
			m_settings.receipt_database,
			"--deliver",
			m_settings.destination_file,
			"--include-reports",
			"--watch",
			"--interval",
			"1",
		};
		std::vector<char*> argv;
		argv.reserve(arguments.size() + 1);
		for (auto& argument : arguments) argv.push_back(argument.data());
		argv.push_back(nullptr);

		char* envp[] = {
			const_cast<char*>("PATH=/usr/local/bin:/usr/bin:/bin"),
			const_cast<char*>("LANG=C.UTF-8"),
			const_cast<char*>("PYTHONNOUSERSITE=1"),
			const_cast<char*>("PYTHONDONTWRITEBYTECODE=1"),
			nullptr,
		};

		posix_spawn_file_actions_t actions;
		int rc = posix_spawn_file_actions_init(&actions);
		if (rc != 0) return rc;
		rc = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
		if (rc == 0) {
#ifdef __GLIBC__
#if __GLIBC_PREREQ(2, 34)
			rc = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
#endif
#endif
		}
		if (rc != 0) {
			posix_spawn_file_actions_destroy(&actions);
			return rc;
		}

		posix_spawnattr_t attributes;
		rc = posix_spawnattr_init(&attributes);
		if (rc != 0) {
			posix_spawn_file_actions_destroy(&actions);
			return rc;
		}
		rc = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
		if (rc == 0) rc = posix_spawnattr_setpgroup(&attributes, 0);
		if (rc == 0) rc = posix_spawnp(&pid, m_settings.python.c_str(), &actions, &attributes, argv.data(), envp);
		posix_spawnattr_destroy(&attributes);
		posix_spawn_file_actions_destroy(&actions);
		return rc;
	};

	while (true) {
		{
			std::lock_guard lock(m_mutex);
			if (m_stop) break;
		}

		pid_t child_pid = -1;
		const int spawn_error = spawn_helper(child_pid);
		if (spawn_error != 0) {
			LogWarning("Crash alert helper could not start; retrying");
			WaitFor(std::chrono::seconds(5));
			continue;
		}
		{
			std::lock_guard lock(m_mutex);
			m_child_pid = static_cast<int>(child_pid);
		}

		int status = 0;
		bool reaped = false;
		while (!reaped) {
			std::unique_lock lock(m_mutex);
			if (m_stop) {
				lock.unlock();
				::kill(-child_pid, SIGTERM);
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
				while (std::chrono::steady_clock::now() < deadline) {
					const pid_t result = ::waitpid(child_pid, &status, WNOHANG);
					if (result == child_pid || (result < 0 && errno == ECHILD)) {
						reaped = true;
						break;
					}
					if (result < 0 && errno != EINTR) break;
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
				}
				if (!reaped) {
					::kill(-child_pid, SIGKILL);
					while (::waitpid(child_pid, &status, 0) < 0 && errno == EINTR) {}
				}
				{
					std::lock_guard state_lock(m_mutex);
					m_child_pid = -1;
				}
				return;
			}

			const pid_t result = ::waitpid(child_pid, &status, WNOHANG);
			if (result == child_pid || (result < 0 && errno == ECHILD)) {
				m_child_pid = -1;
				reaped = true;
				continue;
			}
			if (result < 0 && errno != EINTR) {
				m_child_pid = -1;
				reaped = true;
				continue;
			}
			m_cv.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_stop; });
		}

		{
			std::lock_guard lock(m_mutex);
			if (m_stop) break;
		}
		LogWarning("Crash alert helper stopped unexpectedly; retrying");
		WaitFor(std::chrono::seconds(2));
	}
#endif
}

} // namespace hs::control
