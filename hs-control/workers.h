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

// hs-control's threads (docs/server/management.md, "Threads"): one libuv event loop runs HTTP and timers; slow
// work runs on a pool of workers, each with its own database connection (MariaDB connections are not shared between
// threads); results come back to the loop through LoopQueue (a uv_async_t).

#include "common/database.h"
#include "hs-control/auth/store.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct uv_async_s;

namespace hs::control {

// Runs functions on the event loop's thread. Post may be called from any thread.
class LoopQueue {
public:
	LoopQueue();
	~LoopQueue();

	LoopQueue(const LoopQueue&)            = delete;
	LoopQueue& operator=(const LoopQueue&) = delete;

	void Post(std::function<void()> fn);

private:
	struct Impl;
	std::shared_ptr<Impl> m_impl;
};

struct DbSettings {
	std::string host, user, password, database;
	uint32_t    port = 3306;
};

// One worker's own connection and auth store, and (slice M4b) its content connection: the content database's own
// when eqemu_config.json names one (content_database), else the same connection.
struct WorkerContext {
	Database                             db;
	std::unique_ptr<auth::SqlAuthStore> store;
	bool                                 connected = false;
	Database                             content_db;
	bool                                 content_own       = false;
	bool                                 content_connected = false;

	Database& Content() { return content_own ? content_db : db; }
	bool      ContentReady() const { return content_own ? content_connected : connected; }
};

class Workers {
public:
	// `content`: the content database's settings when it has its own (empty host: the main connection serves it).
	Workers(size_t count, DbSettings settings, DbSettings content = {});
	~Workers();

	Workers(const Workers&)            = delete;
	Workers& operator=(const Workers&) = delete;

	void Run(std::function<void(WorkerContext&)> job);

	// Runs `work` on a worker, then `done` with its result on the event loop.
	template <typename T>
	void Then(LoopQueue& loop, std::function<T(WorkerContext&)> work, std::function<void(T)> done)
	{
		Run([&loop, work = std::move(work), done = std::move(done)](WorkerContext& ctx) mutable {
			auto result = std::make_shared<T>(work(ctx));
			loop.Post([done = std::move(done), result]() mutable { done(std::move(*result)); });
		});
	}

private:
	void Main(size_t index);

	DbSettings                                     m_settings;
	DbSettings                                     m_content;
	std::mutex                                     m_mutex;
	std::condition_variable                        m_cv;
	std::deque<std::function<void(WorkerContext&)>> m_queue;
	std::vector<std::thread>                       m_threads;
	bool                                           m_stop = false;
};

// Jobs that must commit in the order given (slice H5-7: hs_zone_placement and hs_zone_hosts, where a DELETE then an
// INSERT of the same row, or a host's down then up, must not swap): one pool job at a time runs them, oldest first,
// on whichever worker takes it; jobs given while it runs are taken by the same pool job. `run` is Workers::Run (a
// stand-in in the unit tests). Run may be called from any thread.
class SerialLane {
public:
	using Job = std::function<void(WorkerContext&)>;
	explicit SerialLane(std::function<void(Job)> run);
	explicit SerialLane(Workers& workers);

	void Run(Job job);

private:
	struct State {
		std::mutex      mutex;
		std::deque<Job> queue;
		bool            running = false;
	};
	std::function<void(Job)> m_run;
	std::shared_ptr<State>   m_state;
};

} // namespace hs::control
