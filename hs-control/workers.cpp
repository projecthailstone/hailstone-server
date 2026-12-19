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
#include "hs-control/workers.h"

#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"

#include "fmt/format.h"
#include "uv.h"

namespace hs::control {

struct LoopQueue::Impl {
	uv_async_t                        async{};
	std::mutex                        mutex;
	std::vector<std::function<void()>> pending;
	bool                              closed = false;
};

LoopQueue::LoopQueue() : m_impl(std::make_shared<Impl>())
{
	m_impl->async.data = m_impl.get();
	uv_async_init(EQ::EventLoop::Get().Handle(), &m_impl->async, [](uv_async_t* a) {
		auto*                              impl = static_cast<Impl*>(a->data);
		std::vector<std::function<void()>> run;
		{
			std::lock_guard<std::mutex> lock(impl->mutex);
			run.swap(impl->pending);
		}
		for (auto& fn : run) {
			fn();
		}
	});
}

LoopQueue::~LoopQueue()
{
	{
		std::lock_guard<std::mutex> lock(m_impl->mutex);
		m_impl->closed = true;
		m_impl->pending.clear();
	}
	// The handle is closed on the loop; keep the memory until libuv is done with it.
	auto* keep = new std::shared_ptr<Impl>(m_impl);
	m_impl->async.data = keep;
	uv_close(reinterpret_cast<uv_handle_t*>(&m_impl->async), [](uv_handle_t* h) {
		delete static_cast<std::shared_ptr<Impl>*>(h->data);
	});
}

void LoopQueue::Post(std::function<void()> fn)
{
	{
		std::lock_guard<std::mutex> lock(m_impl->mutex);
		if (m_impl->closed) {
			return;
		}
		m_impl->pending.push_back(std::move(fn));
	}
	uv_async_send(&m_impl->async);
}

Workers::Workers(size_t count, DbSettings settings, DbSettings content)
	: m_settings(std::move(settings)), m_content(std::move(content))
{
	for (size_t i = 0; i < count; ++i) {
		m_threads.emplace_back([this, i] { Main(i); });
	}
}

Workers::~Workers()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_stop = true;
	}
	m_cv.notify_all();
	for (auto& t : m_threads) {
		t.join();
	}
}

void Workers::Run(std::function<void(WorkerContext&)> job)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_queue.push_back(std::move(job));
	}
	m_cv.notify_one();
}

void Workers::Main(size_t index)
{
	WorkerContext ctx;
	ctx.connected = ctx.db.Connect(
		m_settings.host, m_settings.user, m_settings.password, m_settings.database, m_settings.port,
		fmt::format("hs-control-worker-{}", index)
	);
	ctx.store = std::make_unique<auth::SqlAuthStore>(ctx.db);
	ctx.content_own = !m_content.host.empty();
	const auto connect_content = [&] {
		if (ctx.content_own && !ctx.content_connected) {
			ctx.content_connected = ctx.content_db.Connect(
				m_content.host, m_content.user, m_content.password, m_content.database, m_content.port,
				fmt::format("hs-control-content-{}", index)
			);
		}
	};
	connect_content();
	while (true) {
		std::function<void(WorkerContext&)> job;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_cv.wait(lock, [this] { return m_stop || !m_queue.empty(); });
			if (m_stop) {
				return; // queued jobs are dropped: their replies would go to a loop that is stopping
			}
			job = std::move(m_queue.front());
			m_queue.pop_front();
		}
		if (!ctx.connected) {
			ctx.connected = ctx.db.Connect(
				m_settings.host, m_settings.user, m_settings.password, m_settings.database, m_settings.port,
				fmt::format("hs-control-worker-{}", index)
			);
		}
		connect_content();
		job(ctx);
	}
}

SerialLane::SerialLane(std::function<void(Job)> run) : m_run(std::move(run)), m_state(std::make_shared<State>())
{
}

SerialLane::SerialLane(Workers& workers) : SerialLane([&workers](Job job) { workers.Run(std::move(job)); })
{
}

void SerialLane::Run(Job job)
{
	{
		std::lock_guard<std::mutex> lock(m_state->mutex);
		m_state->queue.push_back(std::move(job));
		if (m_state->running) {
			return; // the pool job that runs the lane takes it
		}
		m_state->running = true;
	}
	m_run([state = m_state](WorkerContext& ctx) {
		while (true) {
			Job next;
			{
				std::lock_guard<std::mutex> lock(state->mutex);
				if (state->queue.empty()) {
					state->running = false;
					return;
				}
				next = std::move(state->queue.front());
				state->queue.pop_front();
			}
			next(ctx);
		}
	});
}

} // namespace hs::control
