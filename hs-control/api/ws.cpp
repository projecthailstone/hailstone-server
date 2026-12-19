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
// The WebSocket's gate and timers (docs/server/management.md "WebSocket", slice M7). The hub itself is
// hs-control/ws_hub.cpp.

#include "hs-control/api/common.h"
#include "hs-control/ws_hub.h"

#include "common/event/timer.h"
#include "common/hs_audit.h"

#include "fmt/format.h"

namespace hs::control::api {

void PublishEvent(Services& s, const std::string& topic, const json& data)
{
	if (s.hub) {
		s.hub->Publish(topic, data);
	}
}

struct WebSocketGate::Impl {
	Services&                  s;
	ws::Hub&                   hub;
	std::shared_ptr<bool>      alive = std::make_shared<bool>(true);
	std::unique_ptr<EQ::Timer> pump, recheck, audit;
	bool                       rechecking     = false;
	bool                       audit_running  = false;
	uint64_t                   audit_latest   = 0;
	bool                       audit_known    = false;

	Impl(Services& services, ws::Hub& h) : s(services), hub(h) {}

	void Recheck()
	{
		if (rechecking || hub.Count() == 0) {
			return;
		}
		rechecking   = true;
		auto callers = hub.Callers();
		using Result = std::vector<std::pair<uint64_t, std::optional<auth::Caller>>>;
		s.workers.Then<Result>(
			s.loop,
			[&auth = s.auth, callers](WorkerContext& ctx) {
				Result out;
				if (!ctx.connected) {
					return out; // no database: keep everyone until the next check
				}
				for (const auto& [id, caller] : callers) {
					out.emplace_back(id, auth.Revalidate(*ctx.store, caller));
				}
				return out;
			},
			[this, alive = alive](Result r) {
				if (!*alive) {
					return;
				}
				rechecking = false;
				for (const auto& [id, caller] : r) {
					hub.UpdateCaller(id, caller);
				}
			}
		);
	}

	// One socket just opened: its ticket carried the caller as it was up to 30 s ago, so check it now rather than at
	// the next 15 s round (a session that ended meanwhile closes the socket with 4401).
	void RecheckOne(uint64_t id, const auth::Caller& caller)
	{
		s.workers.Then<std::optional<std::optional<auth::Caller>>>(
			s.loop,
			[&auth = s.auth, caller](WorkerContext& ctx) -> std::optional<std::optional<auth::Caller>> {
				if (!ctx.connected) {
					return std::nullopt; // no database: the next round checks
				}
				return auth.Revalidate(*ctx.store, caller);
			},
			[this, alive = alive, id](std::optional<std::optional<auth::Caller>> r) {
				if (!*alive || !r) {
					return;
				}
				hub.UpdateCaller(id, *r);
			}
		);
	}

	// The audit topic: {"latest": id} when rows newer than the last one seen were written (by anyone, world too).
	void PollAudit()
	{
		if (audit_running || !hub.HasSubscribers("audit")) {
			return;
		}
		audit_running = true;
		s.workers.Then<std::optional<uint64_t>>(
			s.loop,
			[](WorkerContext& ctx) -> std::optional<uint64_t> {
				if (!ctx.connected) {
					return std::nullopt;
				}
				auto r = ctx.db.QueryDatabase(fmt::format("SELECT COALESCE(MAX(`id`), 0) FROM `{}`", hs::audit::kTable), false);
				if (!r.Success() || r.RowCount() != 1) {
					return std::nullopt;
				}
				auto row = r.begin();
				return row[0] ? std::strtoull(row[0], nullptr, 10) : 0;
			},
			[this, alive = alive](std::optional<uint64_t> latest) {
				if (!*alive) {
					return;
				}
				audit_running = false;
				if (!latest) {
					return;
				}
				if (audit_known && *latest > audit_latest) {
					hub.Publish("audit", json{{"latest", *latest}});
				}
				audit_known  = true;
				audit_latest = *latest;
			}
		);
	}
};

WebSocketGate::WebSocketGate(Services& services, ws::Hub& hub) : m_impl(std::make_unique<Impl>(services, hub))
{
	auto* impl  = m_impl.get();
	impl->pump    = std::make_unique<EQ::Timer>(250, true, [impl](EQ::Timer*) { impl->hub.PumpJobs(); });
	impl->recheck = std::make_unique<EQ::Timer>(15000, true, [impl](EQ::Timer*) { impl->Recheck(); });
	impl->audit   = std::make_unique<EQ::Timer>(5000, true, [impl](EQ::Timer*) { impl->PollAudit(); });
}

WebSocketGate::~WebSocketGate()
{
	*m_impl->alive = false;
}

uint64_t WebSocketGate::Accept(const http::Request& request, Peer peer, int& status, std::string& error_code)
{
	const auto ticket = request.QueryParam("ticket");
	auto       caller = ticket && !ticket->empty() && ticket->size() <= 64 ? m_impl->s.auth.UseWsTicket(*ticket)
	                                                                       : std::nullopt;
	if (!caller) {
		status     = 401;
		error_code = "not_logged_in";
		return 0;
	}
	if (caller->must_change_password) {
		status     = 403;
		error_code = "password_change_required";
		return 0;
	}
	const auto id = m_impl->hub.Add(*caller, std::move(peer.send), std::move(peer.close));
	m_impl->RecheckOne(id, *caller);
	return id;
}

void WebSocketGate::OnText(uint64_t id, const std::string& text)
{
	m_impl->hub.OnText(id, text);
}

void WebSocketGate::OnClosed(uint64_t id)
{
	m_impl->hub.Remove(id);
}

} // namespace hs::control::api
