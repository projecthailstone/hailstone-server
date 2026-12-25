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

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace hs::control {

struct CrashAlertWatcherSettings {
	std::string python;
	std::string helper_script;
	std::string crash_directory;
	std::string receipt_database;
	std::string destination_file;
};

// Owns the local report poller for hs-control's lifetime. The child receives no database credentials or webhook URL
// in its environment; it reads the URL from the existing private destination file.
class CrashAlertWatcher {
public:
	explicit CrashAlertWatcher(CrashAlertWatcherSettings settings);
	~CrashAlertWatcher();

	CrashAlertWatcher(const CrashAlertWatcher&) = delete;
	CrashAlertWatcher& operator=(const CrashAlertWatcher&) = delete;

	bool Start();
	void Stop();

private:
	void Run();
	void WaitFor(std::chrono::milliseconds duration);

	CrashAlertWatcherSettings m_settings;
	std::mutex m_mutex;
	std::condition_variable m_cv;
	std::thread m_thread;
	bool m_stop = false;
	bool m_started = false;
	int m_child_pid = -1;
};

} // namespace hs::control
