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

// Argon2id passwords and their own bounded pool (docs/server/management.md, "Threads"): crypto_pwhash_str with
// OPSLIMIT_INTERACTIVE and MEMLIMIT_INTERACTIVE, the same call and limits as the login server. A check costs about
// 64 MiB and 0.1 s, so checks run on 2 threads behind a queue of at most 8; a login that finds it full gets 429.

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hs::control::auth {

// "" when the hash cannot be made (out of memory).
std::string HashPassword(std::string_view password);
bool VerifyPassword(const std::string& hash, std::string_view password);

// A real Argon2id hash of a random password, made once: unknown names are checked against it, so a wrong name
// costs the same time as a wrong password.
const std::string& DummyHash();

// "" when acceptable, otherwise why not: 12 to 256 bytes.
std::string PasswordProblem(std::string_view password);

class PasswordPool {
public:
	explicit PasswordPool(size_t threads = 2, size_t max_waiting = 8);
	~PasswordPool();

	PasswordPool(const PasswordPool&)            = delete;
	PasswordPool& operator=(const PasswordPool&) = delete;

	// Queues a job (it runs on a pool thread). False, and the job dropped, when `max_waiting` jobs already wait.
	bool Submit(std::function<void()> job);

	size_t Waiting() const;

	// Stops taking jobs, drops the queued ones and waits for the running ones. The destructor calls it; hs-control
	// also calls it before what the jobs refer to (the api::Services) goes away.
	void Stop();

private:
	void Run();

	mutable std::mutex                m_mutex;
	std::condition_variable           m_cv;
	std::deque<std::function<void()>> m_queue;
	std::vector<std::thread>          m_threads;
	size_t                            m_max_waiting;
	bool                              m_stop = false;
};

} // namespace hs::control::auth
